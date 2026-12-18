#!/usr/bin/env python3
"""Reproducible Emscripten wasm32 Release/ASan/UBSan verification for M4
Localization Bidi/Plural & Hot-Switch stress suite (ADR-0021).

Run from c:/AA/tools/GameEngine with Python 3.11+:
    python -B tests/loc_bidi/verify.py

All build trees, probes, logs, and outputs are written outside the repository at:
    C:/AA/.temp/NovaEngine/loc_bidi/  (or --output)
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
LOC_DIR = REPO_ROOT / "engine" / "localization"
FOUNDATION_DIR = REPO_ROOT / "engine" / "foundation"
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova_loc_bidi"

REQUIRED_FLAGS = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti", "-ffp-contract=off"]
NODE_FLAGS = [
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sSTACK_OVERFLOW_CHECK=2",
]
WASM_IMPORTS_JS = (
    "const fs=require('fs');"
    "const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
    "console.log(JSON.stringify(WebAssembly.Module.imports(mod)));"
)


def wrap_command(command: list) -> list[str]:
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    if os.name == "nt":
        # emar.bat adds a command-shell wrapper to long sanitizer archive
        # commands. Use the SDK response file before cmd.exe hits its limit.
        env["EM_FORCE_RESPONSE_FILES"] = "1"
        tc_root = env.get("NOVA_TOOLCHAIN_ROOT")
        candidates: list[str] = []
        if tc_root:
            candidates.extend([
                str(Path(tc_root) / "emsdk" / "install" / "emscripten"),
                str(Path(tc_root) / "emsdk" / "install" / "bin"),
                str(Path(tc_root) / "emsdk" / "install" / "upstream" / "emscripten"),
                str(Path(tc_root) / "emsdk" / "upstream" / "emscripten"),
                str(Path(tc_root) / "emsdk" / "upstream" / "bin"),
                str(Path(tc_root) / "ninja"),
                str(Path(tc_root)),
            ])
            em_cfg = Path(tc_root) / "emsdk" / ".emscripten"
            if em_cfg.is_file() and not env.get("EM_CONFIG"):
                env["EM_CONFIG"] = str(em_cfg)
        candidates.extend([r"F:\emsdk\upstream\emscripten", r"F:\emsdk\upstream\bin", r"F:\ninja-win"])
        parts = [p for p in candidates if Path(p).is_dir()]
        if parts:
            env["PATH"] = ";".join(parts + [env.get("PATH", "")])
    # Sanitizer runs require either prebuilt sanitizer libs in EM_CACHE or a writable seeded cache.
    if env.get("EM_FROZEN_CACHE"):
        cur_cache = Path(env["EM_CACHE"]) if env.get("EM_CACHE") else None
        san_dir = cur_cache / "sysroot" / "lib" / "wasm32-emscripten" if cur_cache else None
        has_prebuilt_san = (
            san_dir is not None
            and (san_dir / "libasan_rt.a").is_file()
            and (san_dir / "libubsan_rt.a").is_file()
            and (san_dir / "libc-asan.a").is_file()
        )
        if not has_prebuilt_san:
            seed_raw = env.get("NOVA_EM_CACHE_SEED") or env.get("EM_CACHE")
            env.pop("EM_FROZEN_CACHE", None)
            san_cache = out / "em_cache_san"
            san_cache.mkdir(parents=True, exist_ok=True)
            if seed_raw and Path(seed_raw).is_dir():
                shutil.copytree(Path(seed_raw), san_cache, dirs_exist_ok=True)
            env["EM_CACHE"] = str(san_cache)
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def which_tool(name: str, env: dict[str, str]) -> str | None:
    return shutil.which(name, path=env.get("PATH"))


def normalize_output(text: str) -> str:
    return "\n".join(ln.rstrip() for ln in text.replace("\r\n", "\n").replace("\r", "\n").strip().splitlines())


def snapshot_tree(folder: Path) -> dict[str, str]:
    snap: dict[str, str] = {}
    for path in sorted(folder.rglob("*")):
        if path.is_file() and "__pycache__" not in path.parts:
            snap[path.relative_to(REPO_ROOT).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return snap


def parse_summary(text: str) -> dict | None:
    m = re.search(
        r"NOVA_LOC_BIDI_TESTS summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)",
        text,
    )
    if not m:
        return None
    return {
        "cases": int(m.group(1)),
        "checks": int(m.group(2)),
        "failures": int(m.group(3)),
        "failed_cases": int(m.group(4)),
    }


def parse_digest(text: str) -> dict | None:
    m = re.search(
        r"NOVA_LOC_BIDI_DIGEST records=(\d+) fnv=([0-9a-f]{16}) sha256=([0-9a-f]{64})",
        text,
    )
    if not m:
        return None
    return {
        "records": int(m.group(1)),
        "fnv": m.group(2),
        "sha256": m.group(3),
    }


def parse_cases(text: str) -> dict[str, dict]:
    cases: dict[str, dict] = {}
    for m in re.finditer(
        r"^(CASE-\d+)\s+(\S+)\s+(PASS|FAIL)\s+checks=(\d+)\s+records=(\d+)\s+fnv=([0-9a-f]{16})\s+sha256=([0-9a-f]{64})\s+leaks=(\d+)$",
        text,
        re.M,
    ):
        cases[m.group(1)] = {
            "name": m.group(2),
            "status": m.group(3),
            "checks": int(m.group(4)),
            "records": int(m.group(5)),
            "fnv": m.group(6),
            "sha256": m.group(7),
            "leaks": int(m.group(8)),
        }
    return cases


class Runner:
    def __init__(self, out: Path, env: dict[str, str]):
        self.out = out
        self.env = env
        self.logs = out / "logs"
        self.outputs = out / "outputs"
        self.logs.mkdir(parents=True, exist_ok=True)
        self.outputs.mkdir(parents=True, exist_ok=True)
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

    def run(
        self,
        name: str,
        cmd: list,
        cwd: Path | None = None,
        expected: int | None = 0,
        timeout: int = 900,
    ):
        values = wrap_command(cmd)
        readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
        print(f"RUN  {name}: {readable}", flush=True)
        try:
            comp = subprocess.run(
                values,
                cwd=str(cwd) if cwd is not None else str(self.out),
                env=self.env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
            )
            code, stdout, stderr = comp.returncode, comp.stdout, comp.stderr
        except (OSError, subprocess.TimeoutExpired) as exc:
            code, stdout, stderr = -1, "", str(exc)

        (self.logs / f"{name}.log").write_text(
            f"command: {readable}\nexit: {code}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        if expected is not None:
            ok = code == expected
            self.require(ok, f"{name} exit={code} (expected {expected})")
            if not ok and (stderr or stdout):
                tail = (stderr + "\n" + stdout).strip()[-1000:]
                print(f"  tail: {tail}", flush=True)
        return code, stdout, stderr


def run_zero_stl_scan(runner: Runner) -> list[str]:
    stl_pattern = re.compile(
        r"std::(?!(?:move|forward|swap|is_void_v|is_trivially_copyable_v)\b)"
        r"|#include\s*<(?:vector|map|array|string|string_view|memory|algorithm|span|optional|"
        r"functional|unordered_map|unordered_set|set|list|deque|thread|mutex|atomic|chrono|"
        r"iostream|sstream|fstream|filesystem|regex|variant|any|tuple|queue|stack|bitset)>"
    )
    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    violations: list[str] = []
    for path in sources:
        text = path.read_text(encoding="utf-8")
        m = stl_pattern.search(text)
        if m:
            violations.append(f"{path.name}: {m.group(0)}")
    runner.require(
        len(sources) >= 3 and not violations,
        f"zero-STL source scan on tests/loc_bidi files={len(sources)} violations={len(violations)}",
    )
    return violations


def run_emscripten_sanitizer_selfcheck(runner: Runner, out: Path, empp: str, node: str) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    if probe_dir.exists():
        shutil.rmtree(probe_dir)
    probe_dir.mkdir(parents=True, exist_ok=True)
    probe_src = HERE / "sanitizer_selfcheck.cpp"
    foundation_src = FOUNDATION_DIR / "nova_foundation.cpp"

    common_flags = [
        "-std=c++20",
        "-O1",
        "-g",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-exceptions",
        "-fno-rtti",
        "-Wno-limited-postlink-optimizations",
        "-I",
        FOUNDATION_DIR,
    ]

    # 1. ASan MUST catch dangling StringView heap-use-after-free
    uaf_js = probe_dir / "probe_uaf_asan.js"
    runner.run(
        "probe_asan_uaf_build",
        [
            empp,
            *common_flags,
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-DNOVA_PROBE_UAF_VIEW",
            probe_src,
            foundation_src,
            *NODE_FLAGS,
            "-o",
            uaf_js,
        ],
    )
    uaf_code, uaf_out, uaf_err = runner.run("probe_asan_uaf_run", [node, uaf_js], expected=None)
    uaf_combined = uaf_out + "\n" + uaf_err
    asan_caught = uaf_code != 0 and "AddressSanitizer: heap-use-after-free" in uaf_combined
    runner.require(asan_caught, "Emscripten ASan LIVE: caught dangling StringView heap-use-after-free")
    asan_diag = next(
        (ln.strip() for ln in uaf_combined.splitlines() if "AddressSanitizer: heap-use-after-free" in ln),
        "",
    )

    # 2. ASan MUST pass safe owned-String copy with 0 leaks
    safe_js = probe_dir / "probe_safe_asan.js"
    runner.run(
        "probe_asan_safe_build",
        [
            empp,
            *common_flags,
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-DNOVA_PROBE_SAFE_OWNED",
            probe_src,
            foundation_src,
            *NODE_FLAGS,
            "-o",
            safe_js,
        ],
    )
    safe_code, safe_out, _ = runner.run("probe_asan_safe_run", [node, safe_js], expected=0)
    safe_ok = safe_code == 0 and "SAFE_OWNED_PASS" in safe_out
    runner.require(safe_ok, "Emscripten ASan PASS: owned String copy passed with 0 UAF and 0 leaks")

    # 3. UBSan MUST catch intentional signed integer overflow
    ub_js = probe_dir / "probe_ubsan.js"
    runner.run(
        "probe_ubsan_build",
        [
            empp,
            *common_flags,
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
            "-DNOVA_PROBE_UBSAN",
            probe_src,
            foundation_src,
            *NODE_FLAGS,
            "-o",
            ub_js,
        ],
    )
    ub_code, ub_out, ub_err = runner.run("probe_ubsan_run", [node, ub_js], expected=None)
    ub_combined = ub_out + "\n" + ub_err
    ubsan_caught = ub_code != 0 and "runtime error: signed integer overflow" in ub_combined
    runner.require(ubsan_caught, "Emscripten UBSan LIVE: caught intentional signed integer overflow")
    ub_diag = next(
        (ln.strip() for ln in ub_combined.splitlines() if "runtime error: signed integer overflow" in ln),
        "",
    )

    return {
        "asan_uaf_caught": asan_caught,
        "asan_uaf_exit": uaf_code,
        "asan_uaf_diagnostic": asan_diag,
        "asan_safe_owned_pass": safe_ok,
        "ubsan_caught": ubsan_caught,
        "ubsan_exit": ub_code,
        "ubsan_diagnostic": ub_diag,
    }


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
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        build_dir,
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    ]
    if sanitizer:
        cfg_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

    cfg_code, _, _ = runner.run(f"{name}_configure", cfg_cmd)
    if cfg_code != 0:
        return {"exit": cfg_code, "summary": None, "digest": None, "cases": {}, "normalized": ""}

    bld_code, _, _ = runner.run(
        f"{name}_build",
        [tools["cmake"], "--build", build_dir, "--target", "nova_loc_bidi_tests", "--parallel",
         os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6"],
    )
    if bld_code != 0:
        return {"exit": bld_code, "summary": None, "digest": None, "cases": {}, "normalized": ""}

    # Verify strict compile flags on our own sources from compile_commands.json
    cc_path = build_dir / "compile_commands.json"
    if cc_path.is_file():
        cmds = json.loads(cc_path.read_text(encoding="utf-8"))
        own_checked = 0
        for entry in cmds:
            src = Path(entry["file"]).resolve()
            if src.is_relative_to(HERE.resolve()):
                own_checked += 1
                tokens = entry["command"].split()
                missing = [fl for fl in REQUIRED_FLAGS if fl not in tokens]
                runner.require(not missing, f"{name} compile flags {src.name} missing={missing}")
        runner.require(own_checked >= 1, f"{name} compile_commands checked own sources ({own_checked})")
    else:
        runner.require(False, f"{name} compile_commands.json exists")

    extra_info: dict = {}
    exe = build_dir / "bin" / "nova_loc_bidi_tests.js"
    runner.require(exe.is_file(), f"{name} artifact exists: {exe.name}")
    loc_archive = build_dir / "libnova_loc_bidi_localization.a"
    if loc_archive.is_file() and tools.get("llvm-nm"):
        _, nm_out, _ = runner.run(f"{name}_nm_symbols", [tools["llvm-nm"], "-C", loc_archive])
        stl_sym = re.search(r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<", nm_out)
        runner.require(stl_sym is None, f"{name} archive has zero STL container symbols")
    if not sanitizer:
        imp_code, imp_out, _ = runner.run(
            f"{name}_wasm_imports",
            [tools["node"], "-e", WASM_IMPORTS_JS, exe.with_suffix(".wasm")],
        )
        imported = json.loads(imp_out.strip()) if imp_code == 0 and imp_out.strip() else []
        bad = [item for item in imported if item.get("module") not in ("env", "wasi_snapshot_preview1")]
        runner.require(imp_code == 0 and not bad, f"{name} wasm imports Emscripten/WASI only (count={len(imported)})")
        extra_info["wasm_import_count"] = len(imported)
    run_code, stdout, stderr = runner.run(f"{name}_run", [tools["node"], exe])

    combined = stdout + stderr
    (runner.outputs / f"{name}.txt").write_text(combined, encoding="utf-8", newline="\n")
    normalized = normalize_output(stdout)
    summary = parse_summary(stdout)
    digest = parse_digest(stdout)
    cases = parse_cases(stdout)

    runner.require(
        summary is not None
        and summary["cases"] == 4
        and summary["failures"] == 0
        and summary["failed_cases"] == 0
        and "NOVA_LOC_BIDI_TESTS PASS" in stdout,
        f"{name} summary valid: {summary}",
    )
    runner.require(
        len(cases) == 4 and all(c["status"] == "PASS" and c["leaks"] == 0 for c in cases.values()),
        f"{name} all 4 cases PASS with 0 leaks",
    )
    runner.require(digest is not None and digest["records"] > 0, f"{name} digest emitted: {digest}")
    # Ensure ASan/UBSan produced zero sanitizer diagnostics on stderr
    if sanitizer:
        san_err = re.search(r"AddressSanitizer|LeakSanitizer|runtime error:", stderr)
        runner.require(san_err is None, f"{name} zero sanitizer diagnostics on stderr")

    return {
        "exit": run_code,
        "summary": summary,
        "digest": digest,
        "cases": cases,
        "normalized": normalized,
        **extra_info,
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--skip-repo-checks", action="store_true")
    args = parser.parse_args(argv)
    out = args.output.resolve()
    if out.is_relative_to(REPO_ROOT.resolve()):
        parser.error("--output must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)

    env = build_env(out)
    runner = Runner(out, env)

    loc_before = snapshot_tree(LOC_DIR)
    test_before = snapshot_tree(HERE)

    # Tool discovery
    required_names = ("em++", "emcmake", "cmake", "ninja", "node")
    optional_names = ("llvm-nm",)
    tools: dict[str, str] = {}
    for name in required_names:
        found = which_tool(name, env)
        runner.require(found is not None, f"tool available: {name}")
        if found:
            tools[name] = found
    for name in optional_names:
        found = which_tool(name, env)
        if found:
            tools[name] = found
    if runner.failures:
        return 1

    versions: dict[str, str] = {"python": sys.version.splitlines()[0].strip()}
    for name in ("em++", "cmake", "ninja", "node"):
        _, v_out, _ = runner.run(f"version_{name.replace('+', 'p')}", [tools[name], "--version"])
        versions[name] = v_out.splitlines()[0].strip() if v_out else ""

    # 1. Zero-STL source scan
    stl_violations = run_zero_stl_scan(runner)

    # 2. Emscripten ASan/UBSan LIVE selfcheck
    selfcheck = run_emscripten_sanitizer_selfcheck(runner, out, tools["em++"], tools["node"])

    # 3. Build and run Emscripten wasm32 Release, ASan, UBSan (ADR-0021)
    targets = {
        "wasm32_release": build_and_run_target(runner, out, "wasm32_release", tools),
        "wasm32_asan": build_and_run_target(runner, out, "wasm32_asan", tools, sanitizer="address"),
        "wasm32_ubsan": build_and_run_target(runner, out, "wasm32_ubsan", tools, sanitizer="undefined"),
    }

    # 4. Cross-configuration byte-for-byte output & hash parity
    ref = targets["wasm32_release"]
    for cfg in ("wasm32_asan", "wasm32_ubsan"):
        runner.require(
            targets[cfg]["digest"] == ref["digest"] and ref["digest"] is not None,
            f"global SHA-256 & FNV-1a64 digest parity wasm32_release == {cfg}",
        )
        runner.require(
            targets[cfg]["normalized"] == ref["normalized"] and bool(ref["normalized"]),
            f"normalized stdout byte-for-byte parity wasm32_release == {cfg}",
        )

    # 5. Repository gates (ADR-0012 cpp_violations on our scope + scripts unittests + check_docs)
    python = sys.executable
    sys.path.insert(0, str(REPO_ROOT / "scripts"))
    import check_docs as check_docs_mod  # type: ignore

    scoped_cpp_violations: list[str] = []
    for folder in (HERE, LOC_DIR):
        for path in sorted(folder.rglob("*")):
            if path.is_file() and path.suffix.lower() in check_docs_mod.CPP_SUFFIXES:
                rel = path.relative_to(REPO_ROOT).as_posix()
                scoped_cpp_violations.extend(check_docs_mod.cpp_violations(rel, path.read_text(encoding="utf-8-sig")))
    runner.require(
        not scoped_cpp_violations,
        f"ADR-0012 check_docs.cpp_violations on tests/loc_bidi + engine/localization = {len(scoped_cpp_violations)}",
    )

    docs_code = 0
    docs_line = "skipped"
    scoped_doc_errors: list[str] = []
    if not args.skip_repo_checks:
        docs_code, docs_out, docs_err = runner.run(
            "check_docs", [python, "-B", REPO_ROOT / "scripts" / "check_docs.py"], cwd=REPO_ROOT, expected=None
        )
        docs_combined = (docs_out + docs_err).strip()
        docs_line = docs_combined.splitlines()[-1] if docs_combined else ""
        scoped_doc_errors = [
            ln for ln in docs_combined.splitlines()
            if "tests/loc_bidi" in ln or "engine/localization" in ln
        ]
        runner.require(
            not scoped_doc_errors,
            f"check_docs reports 0 violations on tests/loc_bidi & engine/localization (repo exit={docs_code}: {docs_line})",
        )

        unit_code, unit_out, unit_err = runner.run(
            "scripts_unittests",
            [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
            cwd=REPO_ROOT,
        )
        unit_combined = (unit_out + unit_err).strip()
        unit_last = unit_combined.splitlines()[-1].strip() if unit_combined else ""
        runner.require(
            unit_code == 0 and (unit_last == "OK" or unit_last.startswith("OK (")),
            f"scripts unittest ok (exit={unit_code}, last={unit_last})",
        )

    # 6. Source immutability check (engine/localization untouched, tests/loc_bidi untouched)
    loc_after = snapshot_tree(LOC_DIR)
    test_after = snapshot_tree(HERE)
    runner.require(loc_before == loc_after, "engine/localization source tree hashes unchanged")
    runner.require(test_before == test_after, "tests/loc_bidi source tree hashes unchanged")

    all_ok = not runner.failures and all(c["ok"] for c in runner.checks)
    report = {
        "result": "PASS" if all_ok else "FAIL",
        "output_root": str(out),
        "versions": versions,
        "stl_violations": stl_violations,
        "sanitizer_selfcheck": selfcheck,
        "targets": {
            k: {
                "exit": v["exit"],
                "summary": v["summary"],
                "digest": v["digest"],
                "cases": v["cases"],
                **({kk: v[kk] for kk in ("wasm_import_count",) if kk in v}),
            }
            for k, v in targets.items()
        },
        "check_docs_exit": docs_code,
        "check_docs_line": docs_line,
        "scoped_cpp_violations": scoped_cpp_violations,
        "scoped_doc_errors": scoped_doc_errors,
        "checks_passed": sum(1 for c in runner.checks if c["ok"]),
        "checks_total": len(runner.checks),
        "failures": runner.failures,
    }
    summary_path = out / "verification_summary.json"
    summary_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
    print("----")
    print(f"checks={report['checks_passed']}/{report['checks_total']} failures={len(runner.failures)}")
    print(f"summary={summary_path}")
    for f in runner.failures:
        print(f"FAILURE {f}")
    print(f"RESULT {report['result']}")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
