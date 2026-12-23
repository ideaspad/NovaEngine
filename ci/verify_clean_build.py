"""Clean-checkout offline 2D verification driver (ADR-0015 / ADR-0026).

Copies the NovaEngine source tree into an independent out-of-tree workspace
(excluding VCS metadata, build caches, compiled artifacts, and staging dirs),
runs all offline 2D gates from the clean copy, and writes a traceable
clean_build_report.json.

Explicit --target selects a separate, build-only graphics archive check.
Without --target, the complete Web gates run in the clean copy:
  1. scripts/check_docs.py
  2. scripts unit tests (unittest discover -s scripts -p "test_*.py")
  3. tools/project_builder unit tests (unittest discover -s tools/project_builder -p "test_*.py")
  4. tests/final-review unit tests (unittest discover -s tests/final-review -p "test_*.py")
  5. ci unit tests (unittest discover -s ci -p "test_*.py")
  6. ci/perf_regression_gate.py --self-test against ci/perf_baseline.json
  7. wasm-2d full 2D build (isolated EM_CACHE) + 30/30 CTest discovery & JUnit verification
  8. (optional --with-runtime2d-integration) full engine/runtime_2d/verify.py build & test
     inside the clean copy (real daScript 0.6.6 + RmlUi 6.1 + WASM/Chrome WebGL2 regression)
  9. (optional --with-android-ndk) Android NDK arm64-v8a out-of-tree engine build check
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import fnmatch
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET


REPO_ROOT = Path(__file__).resolve().parents[1]
MODULE_TEST_OPTIONS = (
    "SCRIPT_CAPACITY",
    "ASSET",
    "INPUT",
    "AI_PROBE",
    "DIAGNOSTICS",
    "PACKAGING",
    "VFX",
)
EXPECTED_CTEST_COUNTS = {
    "wasm-2d": 30,
}
RUNTIME2D_SUITES = 28
REQUIRED_SHIPPING_ARCHIVES = ("libnova_runtime_2d.a", "libnova_diagnostics.a")
RFC0012_SHIPPING_ZERO_FIELDS = (
    "desktopGlyphRasterizerSymbols",
    "desktopGlyphSymbols",
    "nullDeviceSymbols",
    "forTestSymbols",
    "defaultSandboxSymbols",
    "probeWasmReadySymbols",
)

# Mirrors .gitignore exclusions so no build caches, VCS state, or stray binaries
# leak into the clean verification copy.
EXCLUDED_DIR_NAMES = {
    ".git",
    "__pycache__",
    ".pytest_cache",
    ".mypy_cache",
    ".ruff_cache",
    "build",
    "out",
    "CMakeFiles",
    ".vs",
    ".vscode",
    ".idea",
}
EXCLUDED_DIR_GLOBS = (
    ".nova_staging*",
    ".*.staging",
    ".*.staging-*",
)
EXCLUDED_FILE_NAMES = {
    "debug.log",
    "CMakeCache.txt",
    "cmake_install.cmake",
    "compile_commands.json",
    "CTestTestfile.cmake",
    ".ninja_deps",
    ".ninja_log",
    ".DS_Store",
    "Thumbs.db",
    "desktop.ini",
}
EXCLUDED_FILE_SUFFIXES = {
    ".pyc",
    ".pyo",
    ".pyd",
    ".log",
    ".tmp",
    ".temp",
    ".bak",
    ".swp",
    ".ninja",
    ".o",
    ".obj",
    ".a",
    ".lib",
    ".so",
    ".dylib",
    ".dll",
    ".exe",
    ".pdb",
    ".ilk",
    ".exp",
    ".wasm",
    ".map",
    ".user",
    ".suo",
}


def sha256_file(path: Path) -> str:
    h = sha256()
    with path.open("rb") as fh:
        while chunk := fh.read(1 << 20):
            h.update(chunk)
    return h.hexdigest()


def is_excluded_dir(name: str) -> bool:
    if name in EXCLUDED_DIR_NAMES:
        return True
    return any(fnmatch.fnmatchcase(name, pattern) for pattern in EXCLUDED_DIR_GLOBS)


def is_excluded_file(name: str) -> bool:
    if name in EXCLUDED_FILE_NAMES or name.endswith("~"):
        return True
    if name.endswith("$py.class"):
        return True
    return Path(name).suffix.lower() in EXCLUDED_FILE_SUFFIXES


def scan_source_tree(root: Path) -> tuple[dict[str, tuple[str, int]], list[str]]:
    """Return ({rel_posix: (sha256, size)}, excluded_rel_paths) for a tree."""
    files: dict[str, tuple[str, int]] = {}
    excluded: list[str] = []
    root = root.resolve()
    for current, subdirs, filenames in os.walk(root):
        folder = Path(current)
        kept_dirs: list[str] = []
        for d in sorted(subdirs):
            rel = (folder / d).relative_to(root).as_posix()
            if is_excluded_dir(d):
                excluded.append(rel + "/")
            else:
                kept_dirs.append(d)
        subdirs[:] = kept_dirs
        for fname in sorted(filenames):
            path = folder / fname
            rel = path.relative_to(root).as_posix()
            if is_excluded_file(fname):
                excluded.append(rel)
                continue
            files[rel] = (sha256_file(path), path.stat().st_size)
    return files, excluded


def combined_tree_sha256(file_hashes: dict[str, str]) -> str:
    payload = json.dumps(file_hashes, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return sha256(payload).hexdigest()


def copy_clean_source(source_root: Path, clean_root: Path) -> tuple[dict, dict[str, str]]:
    started = time.monotonic()
    original_meta, excluded = scan_source_tree(source_root)
    if not original_meta:
        raise RuntimeError(f"source tree is empty: {source_root}")

    clean_root.mkdir(parents=True, exist_ok=False)
    for rel in sorted(original_meta):
        dst = clean_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source_root / rel, dst)

    copied_meta, copied_excluded = scan_source_tree(clean_root)
    live_meta, _ = scan_source_tree(source_root)
    orig_hashes = {k: v[0] for k, v in original_meta.items()}
    copied_hashes = {k: v[0] for k, v in copied_meta.items()}
    live_hashes = {k: v[0] for k, v in live_meta.items()}

    if copied_excluded:
        raise RuntimeError(f"clean copy unexpectedly contains excluded paths: {copied_excluded[:10]}")
    if orig_hashes != copied_hashes or orig_hashes != live_hashes:
        changed = sorted(
            k for k in orig_hashes.keys() | copied_hashes.keys() | live_hashes.keys()
            if not (orig_hashes.get(k) == copied_hashes.get(k) == live_hashes.get(k))
        )
        raise RuntimeError(f"source tree drifted during clean copy: {changed[:20]}")

    summary = {
        "source_root": str(source_root),
        "clean_root": str(clean_root),
        "file_count": len(copied_hashes),
        "total_bytes": sum(v[1] for v in copied_meta.values()),
        "combined_sha256": combined_tree_sha256(copied_hashes),
        "combined_sha256_algorithm": "sha256(canonical_json({rel_posix_path: file_sha256}, sort_keys=True))",
        "excluded_count": len(excluded),
        "excluded_sample": excluded[:20],
        "copy_seconds": round(time.monotonic() - started, 3),
    }
    return summary, copied_hashes


def probe_version(argv: list[str], env: dict[str, str]) -> str | None:
    cmd = list(argv)
    if cmd and str(cmd[0]).lower().endswith((".bat", ".cmd")):
        cmd = ["cmd.exe", "/c", *cmd]
    try:
        proc = subprocess.run(
            cmd,
            env=env,
            shell=False,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=30,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    for line in proc.stdout.splitlines():
        text = line.strip()
        if text:
            return text
    return None


def seed_isolated_em_cache(
    em_dir: Path,
    em_cache_dir: Path,
    fallback_seed: Path | None = None,
    *,
    explicit_seed: str = "",
) -> Path | None:
    """An explicitly pinned seed takes precedence over the SDK's bundled cache."""
    src_cache = Path(explicit_seed).resolve() if explicit_seed else em_dir / "cache"
    if explicit_seed and not src_cache.is_dir():
        raise RuntimeError(f"NOVA_EM_CACHE_SEED directory does not exist: {src_cache}")
    if not src_cache.is_dir() and fallback_seed is not None and fallback_seed.is_dir():
        src_cache = fallback_seed
    if src_cache.is_dir():
        if not em_cache_dir.exists():
            shutil.copytree(src_cache, em_cache_dir, ignore=shutil.ignore_patterns("build", "*.lock"))
        return src_cache
    em_cache_dir.mkdir(parents=True, exist_ok=True)
    return None


def resolve_toolchain(toolchain_root_arg: Path | None, temp_dir: Path) -> tuple[dict[str, str], Path, dict]:
    explicit_seed = os.environ.get("NOVA_EM_CACHE_SEED", "").strip()
    if explicit_seed and not Path(explicit_seed).is_dir():
        raise RuntimeError(f"NOVA_EM_CACHE_SEED directory does not exist: {explicit_seed}")
    caller_em_cache = explicit_seed or os.environ.get("EM_CACHE", "").strip()
    caller_emsdk_python = os.environ.get("EMSDK_PYTHON", "").strip()
    env = dict(
        os.environ,
        PYTHONDONTWRITEBYTECODE="1",
        PYTHONUTF8="1",
        PYTHONUNBUFFERED="1",
        GIT_OPTIONAL_LOCKS="0",
        BINARYEN_CORES=os.environ.get("BINARYEN_CORES", "3"),
        TEMP=str(temp_dir),
        TMP=str(temp_dir),
        TMPDIR=str(temp_dir),
    )
    env["PATH"] = os.pathsep.join(p for p in env.get("PATH", "").split(os.pathsep)
                                 if p and "w64devkit" not in p.lower())
    for key in (
        "EM_CACHE",
        "EM_FROZEN_CACHE",
        "EMSDK",
        "EMSDK_NODE",
        "EMSDK_PYTHON",
        "CC",
        "CXX",
        "CMAKE_TOOLCHAIN_FILE",
    ):
        env.pop(key, None)

    tc_str = str(toolchain_root_arg) if toolchain_root_arg else env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    tc_root = Path(tc_str).resolve() if tc_str else None
    if tc_root is not None:
        if not tc_root.is_dir():
            raise RuntimeError(f"NOVA_TOOLCHAIN_ROOT directory does not exist: {tc_root}")
        em_dir = tc_root / "emsdk/install/emscripten"
        if not em_dir.is_dir():
            em_dir = tc_root / "emsdk/upstream/emscripten"
        if not em_dir.is_dir():
            raise RuntimeError(f"NOVA_TOOLCHAIN_ROOT has no Emscripten installation: {tc_root}")
        em_bin = em_dir.parent / "bin"
        ninja_dir = tc_root if (tc_root / "ninja.exe").is_file() else tc_root / "ninja-win"
        prepend = [str(p) for p in (em_dir, ninja_dir, em_bin) if p.is_dir()]
        env["PATH"] = os.pathsep.join(prepend + [env.get("PATH", "")])
        env["NOVA_TOOLCHAIN_ROOT"] = str(tc_root)
        em_cfg = tc_root / "emsdk/.emscripten"
        if em_cfg.is_file():
            env["EM_CONFIG"] = str(em_cfg)
        else:
            env.pop("EM_CONFIG", None)
    elif caller_emsdk_python and Path(caller_emsdk_python).is_file():
        # Preserve caller EMSDK_PYTHON for standalone/dotnet Emscripten packs when NOVA_TOOLCHAIN_ROOT is unset.
        env["EMSDK_PYTHON"] = caller_emsdk_python

    def find_tool(names: tuple[str, ...]) -> str | None:
        for name in names:
            found = shutil.which(name, path=env["PATH"])
            if found:
                return found
        return None

    required_tools = (
        ("cmake", ("cmake", "cmake.exe")),
        ("ctest", ("ctest", "ctest.exe")),
        ("ninja", ("ninja", "ninja.exe")),
        ("em++", ("em++", "em++.bat")),
        ("node", ("node", "node.exe")),
    )
    resolved_tools = {label: find_tool(names) for label, names in required_tools}
    missing_tools = [label for label, found in resolved_tools.items() if not found]
    if missing_tools:
        raise RuntimeError(
            "missing required tool(s) in PATH: "
            + ", ".join(missing_tools)
            + " (pass --toolchain-root / set NOVA_TOOLCHAIN_ROOT or add them to PATH)"
        )
    cmake = resolved_tools["cmake"]
    ctest = resolved_tools["ctest"]
    ninja = resolved_tools["ninja"]
    emxx = resolved_tools["em++"]
    node = resolved_tools["node"]
    assert cmake and ctest and ninja and emxx and node

    if tc_root is not None and Path(emxx).resolve().parent != em_dir.resolve():
        raise RuntimeError(f"NOVA_TOOLCHAIN_ROOT requires em++ in {em_dir}, found {emxx}")
    em_dir = Path(emxx).resolve().parent
    em_toolchain = em_dir / "cmake/Modules/Platform/Emscripten.cmake"
    if not em_toolchain.is_file():
        raise RuntimeError(f"Emscripten CMake toolchain file not found: {em_toolchain}")

    seed_cache_path: Path | None = None
    if caller_em_cache and Path(caller_em_cache).is_dir():
        seed_cache_path = Path(caller_em_cache).resolve()
    elif tc_root is not None and (tc_root / "emsdk/cache").is_dir():
        seed_cache_path = (tc_root / "emsdk/cache").resolve()
    seed_cache = str(seed_cache_path) if seed_cache_path is not None else None
    info = {
        "nova_toolchain_root": str(tc_root) if tc_root else None,
        "em_config": env.get("EM_CONFIG"),
        "em_cache_seed": seed_cache,
        "tools": {
            "python": {"path": sys.executable, "version": sys.version.split()[0]},
            "cmake": {"path": cmake, "version": probe_version([cmake, "--version"], env)},
            "ctest": {"path": ctest, "version": probe_version([ctest, "--version"], env)},
            "ninja": {"path": ninja, "version": probe_version([ninja, "--version"], env)},
            "em++": {"path": emxx, "version": probe_version([emxx, "--version"], env)},
            "node": {"path": node, "version": probe_version([node, "--version"], env)},
        },
    }
    return env, em_dir, info


def run_command(log_path: Path, step_name: str, argv: list[str], cwd: Path, env: dict[str, str]) -> dict:
    log_path.parent.mkdir(parents=True, exist_ok=True)
    started = time.monotonic()
    with log_path.open("wb") as stream:
        try:
            proc = subprocess.run(
                argv,
                cwd=cwd,
                env=env,
                shell=False,
                stdout=stream,
                stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL,
            )
            exit_code = proc.returncode
        except OSError as exc:
            stream.write(f"OSError: {exc}\n".encode("utf-8"))
            exit_code = -1
    elapsed = round(time.monotonic() - started, 3)
    return {
        "step": step_name,
        "argv": argv,
        "cwd": str(cwd),
        "exit_code": exit_code,
        "seconds": elapsed,
        "log": str(log_path),
        "log_sha256": sha256_file(log_path),
    }


def parse_unittest_log(log_path: Path) -> dict:
    text = log_path.read_text(encoding="utf-8", errors="replace")
    matches = re.findall(r"^Ran (\d+) tests? in ([\d.]+)s\s*$", text, re.MULTILINE)
    ok = len(matches) == 1 and int(matches[0][0]) > 0 and text.strip().endswith("\nOK")
    return {
        "tests_run": int(matches[0][0]) if len(matches) == 1 else 0,
        "reported_seconds": float(matches[0][1]) if len(matches) == 1 else None,
        "ok": ok,
    }


def parse_junit(junit_path: Path, expected_count: int) -> dict:
    root = ET.parse(junit_path).getroot()
    cases = root.findall(".//testcase")
    passed = 0
    failed = 0
    errors = 0
    skipped = 0
    duration_total = 0.0
    names: list[str] = []
    for case in cases:
        names.append(case.attrib["name"])
        try:
            duration_total += float(case.attrib.get("time", "0") or 0.0)
        except ValueError:
            pass
        if case.find("failure") is not None:
            failed += 1
        elif case.find("error") is not None:
            errors += 1
        elif case.find("skipped") is not None:
            skipped += 1
        elif case.get("status") == "run":
            passed += 1
        else:
            failed += 1
    total = len(cases)
    # Check names against the same independent manifest as the CLI. A repeated
    # test can otherwise hide a missing target even in a "30/30" summary.
    checker = runpy.run_path(str(REPO_ROOT / "ci/check_ctest.py"))
    validation_error = None
    try:
        checker["check_results"](root, wasm=True)
    except ValueError as exc:
        validation_error = str(exc)
    ok = (validation_error is None and total == passed == expected_count == EXPECTED_CTEST_COUNTS["wasm-2d"])
    return {
        "validation_error": validation_error,
        "expected": expected_count,
        "total": total,
        "passed": passed,
        "failed": failed,
        "errors": errors,
        "skipped": skipped,
        "duration_seconds": round(duration_total, 3),
        "junit_path": str(junit_path),
        "junit_sha256": sha256_file(junit_path),
        "ok": ok,
        "tests": sorted(names),
    }


def run_profile(
    profile: str,
    clean_src: Path,
    build_dir: Path,
    junit_path: Path,
    log_dir: Path,
    env: dict[str, str],
    em_dir: Path,
    jobs: int,
    em_cache_dir: Path | None,
    *,
    fallback_em_cache_seed: Path | None = None,
) -> tuple[dict, dict | None]:
    if profile != "wasm-2d":
        raise ValueError(
            f"ADR-0021 retired clean-build profile {profile!r}; only 'wasm-2d' is supported"
        )
    started = time.monotonic()
    run_env = dict(env)
    assert em_cache_dir is not None
    seed_isolated_em_cache(em_dir, em_cache_dir, fallback_seed=fallback_em_cache_seed,
                           explicit_seed=env.get("NOVA_EM_CACHE_SEED", "").strip())
    run_env["EM_CACHE"] = str(em_cache_dir)

    cmake = shutil.which("cmake", path=run_env["PATH"]) or "cmake"
    ctest = shutil.which("ctest", path=run_env["PATH"]) or "ctest"
    node = shutil.which("node", path=run_env["PATH"]) or "node"

    toolchain_file = (em_dir / "cmake/Modules/Platform/Emscripten.cmake").as_posix()
    configure_cmd = [
        cmake,
        "-S", str(clean_src),
        "-B", str(build_dir),
        "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        "-DNOVA_BUILD_HEADLESS=ON",
        "-DNOVA_BUILD_RENDERING=ON",
        "-DBUILD_TESTING=ON",
        *(f"-DNOVA_BUILD_{opt}_TESTS=ON" for opt in MODULE_TEST_OPTIONS),
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain_file}",
        f"-DCMAKE_CROSSCOMPILING_EMULATOR={Path(node).as_posix()}",
    ]

    check_cmd = [sys.executable, "-B", str(clean_src / "ci/check_ctest.py"), str(build_dir), "--wasm"]

    junit_path.parent.mkdir(parents=True, exist_ok=True)
    plan = [
        ("configure", configure_cmd),
        ("build", [cmake, "--build", str(build_dir), "--parallel", str(jobs)]),
        ("discover", check_cmd),
        ("ctest", [ctest, "--test-dir", str(build_dir), "--output-on-failure", "--no-tests=error", "--output-junit", str(junit_path)]),
        ("validate", [*check_cmd, "--junit", str(junit_path)]),
    ]

    substeps: list[dict] = []
    ok = True
    error_msg: str | None = None
    for subname, argv in plan:
        res = run_command(log_dir / f"{profile}_{subname}.log", subname, argv, clean_src, run_env)
        substeps.append(res)
        if res["exit_code"] != 0:
            ok = False
            error_msg = f"{profile}/{subname} exited {res['exit_code']} (see {res['log']})"
            break

    junit_stats: dict | None = None
    if junit_path.is_file():
        junit_stats = parse_junit(junit_path, EXPECTED_CTEST_COUNTS[profile])
        if not junit_stats["ok"]:
            ok = False
            error_msg = error_msg or junit_stats["validation_error"] or (
                f"{profile} JUnit count mismatch: {junit_stats['passed']}/{junit_stats['expected']}"
            )
    elif ok:
        ok = False
        error_msg = f"{profile} missing JUnit report: {junit_path}"

    step_record = {
        "name": profile,
        "status": "pass" if ok else "fail",
        "seconds": round(time.monotonic() - started, 3),
        "build_dir": str(build_dir),
        "isolated_em_cache": str(em_cache_dir),
        "commands": substeps,
    }
    if error_msg:
        step_record["error"] = error_msg
    return step_record, junit_stats


def validate_runtime2d_report(
    report_data: dict,
    log_text: str,
    *,
    skip_chrome: bool = False,
) -> tuple[bool, list[str]]:
    """Validate structured output of engine/runtime_2d/verify.py (ADR-0021: WASM + Chrome WebGL2)."""
    errors: list[str] = []
    if not isinstance(report_data, dict):
        return False, ["runtime_2d report must be an object"]

    def section(name: str) -> dict:
        value = report_data.get(name)
        return value if isinstance(value, dict) else {}

    if "ALL CHECKS PASSED." not in log_text:
        errors.append("missing 'ALL CHECKS PASSED.' marker in runtime2d_integration log")
    if report_data.get("target") != "engine/runtime_2d":
        errors.append(f"unexpected target={report_data.get('target')!r}")
    if report_data.get("platformMatrix") != "wasm32-emscripten+webgl2":
        errors.append(f"unexpected platformMatrix={report_data.get('platformMatrix')!r}")
    expected_keys = {
        "target", "platformMatrix", "staticAudits", "shaders", "headerIsolation",
        "wasmTests", "shippingIsolation", "activeModules", "wasmWebGL2Gpu", "repoChecks",
    }
    if set(report_data) != expected_keys:
        errors.append(f"unexpected Runtime2D fields: {sorted(set(report_data) ^ expected_keys)}")
    static_audits = section("staticAudits")
    checked = static_audits.get("checkedFiles")
    zero_fields = ("examplesRefs", "saveRefs", "animRefs", "win32Refs", "stlViolations")
    if (type(checked) is not int or checked <= 0
            or any(type(static_audits.get(key)) is not int or static_audits.get(key) != 0 for key in zero_fields)):
        errors.append(f"staticAudits failed: {static_audits}")
    if report_data.get("shaders") != "PASS":
        errors.append(f"shaders={report_data.get('shaders')!r}")
    header_iso = section("headerIsolation")
    if (header_iso.get("status") != "PASS" or header_iso.get("leakedHeaders") != 0
            or header_iso.get("compiler") != "em++"):
        errors.append(f"headerIsolation failed: {header_iso}")
    wasm = section("wasmTests")
    cases = runpy.run_path(str(REPO_ROOT / "ci/runtime2d_cases.py"))
    errors.extend(cases["check_cases"](wasm.get("childPrograms"), log_text))
    errors.extend(cases["check_suites"](wasm.get("inProcessCases"), wasm.get("suites"), log_text))
    tail = wasm.get("outputTail")
    if (wasm.get("status") != "PASS" or type(wasm.get("suites")) is not int
            or wasm.get("suites") < RUNTIME2D_SUITES
            or not isinstance(tail, list) or "PASS: engine/runtime_2d test suite (0 failures)" not in tail
            or wasm.get("mapAudit") != {"map": "nova_runtime_2d_tests.map", "animRefs": 0, "saveRefs": 0}):
        errors.append(f"wasmTests failed: {wasm}")

    ship_iso = section("shippingIsolation")
    ship_iso_required_keys = {
        "status", "nmTool", "scannedArchives", "aiProbeSymbols", "debugDrawSymbols",
        "scopedCpuZoneSymbols", "mapForbiddenRefs", "mapAudit", "probeOutput",
    }
    ship_iso_allowed_keys = ship_iso_required_keys | set(RFC0012_SHIPPING_ZERO_FIELDS)
    ship_zero_fields = ("aiProbeSymbols", "debugDrawSymbols", "scopedCpuZoneSymbols", "mapForbiddenRefs")
    present_rfc0012_zero_fields = tuple(k for k in RFC0012_SHIPPING_ZERO_FIELDS if k in ship_iso)
    scanned_archives = ship_iso.get("scannedArchives")
    archives_ok = (
        isinstance(scanned_archives, list)
        and len(scanned_archives) == len(set(scanned_archives))
        and all(isinstance(a, str) and a.endswith(".a") and len(a) > 2 for a in scanned_archives)
        and set(REQUIRED_SHIPPING_ARCHIVES).issubset(scanned_archives)
    )
    nm_tool = ship_iso.get("nmTool")
    if (not ship_iso_required_keys.issubset(ship_iso)
            or not set(ship_iso).issubset(ship_iso_allowed_keys)
            or ship_iso.get("status") != "PASS"
            or not isinstance(nm_tool, str) or nm_tool.lower().split(".")[0] not in ("llvm-nm", "emnm")
            or not archives_ok
            or any(type(ship_iso.get(k)) is not int or ship_iso.get(k) != 0
                   for k in (*ship_zero_fields, *present_rfc0012_zero_fields))
            or ship_iso.get("mapAudit") != {
                "map": "nova_runtime_2d_shipping_probe.map", "animRefs": 0, "saveRefs": 0,
            }
            or ship_iso.get("probeOutput") != "PASS: shipping_probe liveResources=0 pendingDeferred=0 leaks=0"):
        errors.append(f"shippingIsolation failed: {ship_iso}")

    def exact_typed_dict(actual: object, expected: dict) -> bool:
        return (
            isinstance(actual, dict)
            and set(actual) == set(expected)
            and all(type(actual[k]) is type(v) and actual[k] == v for k, v in expected.items())
        )

    core_modules = {
        "uiSystem": True,
        "uiWindowStack": True,
        "rhiDevice": True,
        "renderGraph": True,
        "renderer2D": True,
        "shaderLibrary": True,
        "assetManager": True,
        "palAsyncReadQueue": True,
        "vfxSystem": True,
    }
    expected_dev_modules = {
        "buildProfile": "Development",
        "shippingProfile": False,
        "aiProbeCompiled": True,
        "aiProbeActive": True,
        "debugDrawCompiled": True,
        "scopedCpuZoneCompiled": True,
        **core_modules,
    }
    expected_ship_modules = {
        "buildProfile": "Shipping",
        "shippingProfile": True,
        "aiProbeCompiled": False,
        "aiProbeActive": False,
        "debugDrawCompiled": False,
        "scopedCpuZoneCompiled": False,
        **core_modules,
        "liveResources": 0,
        "pendingDeferred": 0,
    }
    active_mods = section("activeModules")
    if (set(active_mods) != {"development", "shipping"}
            or not exact_typed_dict(active_mods.get("development"), expected_dev_modules)
            or not exact_typed_dict(active_mods.get("shipping"), expected_ship_modules)):
        errors.append(f"activeModules failed: {active_mods}")
    gpu = section("wasmWebGL2Gpu")
    if skip_chrome:
        if gpu.get("status") != "SKIPPED":
            errors.append("diagnostic --skip-chrome run requires SKIPPED")
    elif (gpu.get("status") != "PASS" or not isinstance(gpu.get("report"), str)
          or not gpu["report"].startswith("PASS|")
          or gpu.get("mapAudit") != {"map": "nova_runtime_2d_webgl2_verify.map", "animRefs": 0, "saveRefs": 0}):
        errors.append(f"wasmWebGL2Gpu failed: {gpu}")
    checks = section("repoChecks")
    if checks.get("scriptsUnittest") != "PASS" or checks.get("scriptsTail") != "OK":
        errors.append(f"repoChecks failed: {checks}")
    return len(errors) == 0, errors


def build_runtime2d_command(
    clean_src: Path,
    rt2d_out: Path,
    *,
    skip_chrome: bool = False,
) -> list[str]:
    argv = [
        sys.executable,
        "-B",
        str(clean_src / "engine/runtime_2d/verify.py"),
        "--out",
        str(rt2d_out),
    ]
    if skip_chrome:
        argv.append("--skip-chrome")
    return argv


def run_runtime2d_integration(
    *,
    clean_src: Path,
    rt2d_out: Path,
    log_dir: Path,
    env: dict[str, str],
    em_dir: Path,
    skip_chrome: bool = False,
    fallback_em_cache_seed: Path | None = None,
) -> tuple[dict, dict]:
    """Run full engine/runtime_2d/verify.py (real daScript + RmlUi + WASM/Chrome WebGL2) inside clean copy."""
    started = time.monotonic()
    rt2d_out.mkdir(parents=True, exist_ok=True)
    em_cache_dir = rt2d_out / "em_cache"
    seed_isolated_em_cache(em_dir, em_cache_dir, fallback_seed=fallback_em_cache_seed,
                           explicit_seed=env.get("NOVA_EM_CACHE_SEED", "").strip())

    rt2d_env = dict(env, EM_CACHE=str(em_cache_dir))
    argv = build_runtime2d_command(clean_src, rt2d_out, skip_chrome=skip_chrome)
    res = run_command(log_dir / "runtime2d_integration.log", "runtime2d_integration", argv, clean_src, rt2d_env)

    ok = res["exit_code"] == 0
    errors: list[str] = []
    if not ok:
        errors.append(f"runtime2d_integration exited {res['exit_code']} (see {res['log']})")

    report_path = rt2d_out / "verify_report.json"
    report_data: dict | None = None
    report_sha: str | None = None
    if report_path.is_file():
        report_sha = sha256_file(report_path)
        try:
            report_data = json.loads(report_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            ok = False
            errors.append(f"failed to parse {report_path}: {exc}")
        if not isinstance(report_data, dict):
            ok = False
            report_data = None
            errors.append("runtime_2d report must be an object")
        else:
            log_text = Path(res["log"]).read_text(encoding="utf-8", errors="replace")
            valid, val_errors = validate_runtime2d_report(
                report_data,
                log_text,
                skip_chrome=skip_chrome,
            )
            if not valid:
                ok = False
                errors.extend(val_errors)
    elif ok:
        ok = False
        errors.append(f"runtime2d_integration missing verify_report.json: {report_path}")

    # A successful diagnostic build without Chrome cannot satisfy integration.
    status = "diagnostic" if ok and skip_chrome else "pass" if ok else "fail"
    summary = {
        "enabled": True,
        "status": status,
        "skip_chrome": skip_chrome,
        "out_dir": str(rt2d_out),
        "isolated_em_cache": str(em_cache_dir),
        "report_path": str(report_path) if report_path.is_file() else None,
        "report_sha256": report_sha,
        "static_audits": report_data.get("staticAudits") if report_data else None,
        "shaders": report_data.get("shaders") if report_data else None,
        "header_isolation": report_data.get("headerIsolation") if report_data else None,
        "wasm_tests": report_data["wasmTests"]["status"] if ok else None,
        "wasm_webgl2_gpu": report_data["wasmWebGL2Gpu"]["status"] if ok else None,
        "validation_errors": errors,
    }
    step_record: dict = {
        "name": "runtime2d_integration",
        "status": status,
        "seconds": round(time.monotonic() - started, 3),
        "out_dir": str(rt2d_out),
        "isolated_em_cache": str(em_cache_dir),
        "commands": [res],
    }
    if errors:
        step_record["error"] = "; ".join(errors)
    return step_record, summary


def resolve_android_ndk_toolchain(ndk_arg: Path | None, env: dict[str, str]) -> Path:
    def pinned(root: Path, setting: str) -> Path:
        toolchain = root.resolve() / "build/cmake/android.toolchain.cmake"
        if not toolchain.is_file():
            raise RuntimeError(f"{setting}: Android NDK toolchain file not found: {toolchain}")
        return toolchain

    if ndk_arg is not None:
        return pinned(ndk_arg, "--android-ndk")
    for key in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK"):
        val = env.get(key, "").strip()
        if val:
            return pinned(Path(val), key)
    candidates: list[Path] = []
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_root:
        tc_path = Path(tc_root)
        candidates.extend(sorted(tc_path.glob("android-ndk*")))
        candidates.extend(sorted((tc_path / "android-sdk/ndk").glob("*")) if (tc_path / "android-sdk/ndk").is_dir() else [])
    for cand in candidates:
        toolchain = cand.resolve() / "build/cmake/android.toolchain.cmake"
        if toolchain.is_file():
            return toolchain
    raise RuntimeError(
        "Android NDK toolchain file (build/cmake/android.toolchain.cmake) not found; "
        "pass --android-ndk or set ANDROID_NDK_HOME"
    )


def run_android_ndk_build(
    *,
    clean_src: Path,
    build_dir: Path,
    log_dir: Path,
    env: dict[str, str],
    ndk_toolchain: Path,
    jobs: int,
    abi: str = "arm64-v8a",
    android_platform: str = "android-29",
) -> tuple[dict, dict]:
    started = time.monotonic()
    cmake = shutil.which("cmake", path=env["PATH"]) or "cmake"
    plan = [
        ("configure", [
            cmake,
            "-S", str(clean_src),
            "-B", str(build_dir),
            "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DCMAKE_TOOLCHAIN_FILE={ndk_toolchain.as_posix()}",
            f"-DANDROID_ABI={abi}",
            f"-DANDROID_PLATFORM={android_platform}",
            "-DNOVA_BUILD_HEADLESS=ON",
            "-DNOVA_BUILD_RENDERING=ON",
            "-DBUILD_TESTING=OFF",
        ]),
        ("build", [cmake, "--build", str(build_dir), "--parallel", str(jobs)]),
    ]
    substeps: list[dict] = []
    ok = True
    error_msg: str | None = None
    for subname, argv in plan:
        res = run_command(log_dir / f"android_ndk_{subname}.log", subname, argv, clean_src, env)
        substeps.append(res)
        if res["exit_code"] != 0:
            ok = False
            error_msg = f"android_ndk/{subname} exited {res['exit_code']} (see {res['log']})"
            break
    summary = {
        "enabled": True,
        "status": "pass" if ok else "fail",
        "abi": abi,
        "platform": android_platform,
        "toolchain_file": str(ndk_toolchain),
        "build_dir": str(build_dir),
    }
    step_record: dict = {
        "name": "android-ndk",
        "status": "pass" if ok else "fail",
        "seconds": round(time.monotonic() - started, 3),
        "build_dir": str(build_dir),
        "commands": substeps,
    }
    if error_msg:
        step_record["error"] = error_msg
    return step_record, summary


def ensure_out_of_tree(output_dir: Path, source_root: Path) -> None:
    resolved_out = output_dir.resolve()
    resolved_src = source_root.resolve()
    if resolved_out == resolved_src or resolved_out.is_relative_to(resolved_src):
        raise ValueError(f"--output must be outside the source tree: {resolved_out}")
    if resolved_src.is_relative_to(resolved_out):
        raise ValueError(f"--output cannot be a parent of the source tree: {resolved_out}")


def check_backend_archive(build_dir: Path, target: str, backend: str, library: str) -> dict:
    cache = build_dir / "CMakeCache.txt"
    values = {}
    for line in cache.read_text(encoding="utf-8").splitlines():
        match = re.fullmatch(r"(NOVA_TARGET|NOVA_BACKEND):STRING=(.*)", line)
        if match:
            values[match[1]] = match[2]
    if values != {"NOVA_TARGET": target, "NOVA_BACKEND": backend}:
        raise RuntimeError(f"expected {target}/{backend} in CMake cache, got {values}")
    filename = library + ".lib" if target == "windows" else f"lib{library}.a"
    files = list(build_dir.rglob(filename))
    if len(files) != 1 or not files[0].resolve().is_relative_to(build_dir.resolve()):
        raise RuntimeError(f"expected one local {filename}, got {files}")
    archive = files[0]
    with archive.open("rb") as stream:
        magic, member = stream.read(8), stream.read(60)
        size = member[48:58].strip()
        if (magic != b"!<arch>\n" or len(member) != 60 or member[-2:] != b"`\n"
                or not size.isdigit() or not 0 < int(size) <= archive.stat().st_size - stream.tell()):
            raise RuntimeError(f"invalid or empty archive: {archive}")
    return {"path": str(archive), "sha256": sha256_file(archive),
            "bytes": archive.stat().st_size, "cmake_cache_sha256": sha256_file(cache)}


def build_graphics_archive(args, profile, out_dir: Path, clean_src: Path) -> dict:
    """N00 compile-only probe. Never run cross-compiled binaries on the host."""
    platform_label, backend, library = profile
    target = args.target
    tmp = out_dir / "tmp"
    build_dir = out_dir / "backend"
    flags = [f"-DNOVA_TARGET={target}", f"-DNOVA_BACKEND={backend}",
             "-DNOVA_BUILD_RHI_BACKENDS=ON", "-DBUILD_TESTING=OFF",
             "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    result = {"name": "backend-archive", "target": target, "backend": backend, "platform": platform_label,
              "library": library, "status": "fail", "commands": []}
    try:
        env = dict(os.environ, TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp),
                   PYTHONDONTWRITEBYTECODE="1")
        for key in ("CMAKE_TOOLCHAIN_FILE", "CC", "CXX", "CMAKE_GENERATOR_PLATFORM"):
            env.pop(key, None)
        generator = "Ninja"
        if target == "web":
            env, em_dir, result["toolchain"] = resolve_toolchain(args.toolchain_root, tmp)
            seed = result["toolchain"]["em_cache_seed"]
            seed_isolated_em_cache(em_dir, out_dir / "em-cache", Path(seed) if seed else None,
                                   explicit_seed=env.get("NOVA_EM_CACHE_SEED", "").strip())
            env["EM_CACHE"] = str(out_dir / "em-cache")
            flags.append(f"-DCMAKE_TOOLCHAIN_FILE={em_dir.as_posix()}/cmake/Modules/Platform/Emscripten.cmake")
        elif target == "android":
            ndk = resolve_android_ndk_toolchain(args.android_ndk, env)
            result["toolchain"] = {"path": str(ndk), "sha256": sha256_file(ndk)}
            flags += [f"-DCMAKE_TOOLCHAIN_FILE={ndk.as_posix()}", "-DANDROID_ABI=arm64-v8a",
                      "-DANDROID_PLATFORM=android-29"]
            if backend == "Vulkan":
                vma = args.vma_include or env.get("NOVA_VMA_INCLUDE")
                if not vma or not (Path(vma) / "vk_mem_alloc.h").is_file():
                    raise RuntimeError(f"android/Vulkan requires --vma-include containing vk_mem_alloc.h, got {vma}")
                flags.append(f"-DNOVA_VMA_INCLUDE={Path(vma).resolve().as_posix()}")
                result["toolchain"]["vma_sha256"] = sha256_file(Path(vma) / "vk_mem_alloc.h")
        elif target == "windows":
            if sys.platform != "win32":
                raise RuntimeError("windows/D3D12 requires an x64 MSVC host")
            if not shutil.which("cl.exe", path=env["PATH"]):
                raise RuntimeError("windows/D3D12 requires the x64 MSVC developer environment (cl.exe)")
            flags += ["-DCMAKE_C_COMPILER=cl.exe", "-DCMAKE_CXX_COMPILER=cl.exe"]
        elif target == "ios":
            if sys.platform != "darwin":
                raise RuntimeError("ios/Metal requires macOS, Xcode and the iPhoneOS device SDK")
            generator = "Xcode"
            flags += ["-DCMAKE_SYSTEM_NAME=iOS", "-DCMAKE_OSX_SYSROOT=iphoneos",
                      "-DCMAKE_OSX_ARCHITECTURES=arm64"]
        cmake = shutil.which("cmake", path=env["PATH"]) or "cmake"
        plan = [
            ("configure", [cmake, "-S", str(clean_src), "-B", str(build_dir), "-G", generator, *flags]),
            ("build", [cmake, "--build", str(build_dir), "--config", "Release",
                       "--parallel", str(args.jobs), "--target", library]),
        ]
        for step, argv in plan:
            log = out_dir / "logs" / f"{step}.log"
            command = run_command(log, step, argv, clean_src, env)
            result["commands"].append(command)
            if command["exit_code"]:
                raise RuntimeError(f"{target}/{backend} {step} failed, see {log}")
        result["artifact"] = check_backend_archive(build_dir, target, backend, library)
        result["status"] = "pass"
    except (OSError, RuntimeError) as exc:
        result["error"] = str(exc)
    return result


def check_source_after_build(clean_src: Path, hashes: dict, summary: dict) -> bool:
    post_meta, post_excluded = scan_source_tree(clean_src)
    post_hashes = {k: v[0] for k, v in post_meta.items()}
    drift = sorted(k for k in hashes.keys() | post_hashes.keys() if hashes.get(k) != post_hashes.get(k))
    drift.extend(f"excluded:{p}" for p in post_excluded)
    summary.update(post_run_clean=not drift, post_run_drift=drift)
    return not drift


def write_report(out_dir: Path, report: dict, extra: Path | None) -> Path:
    report_path = out_dir / "clean_build_report.json"
    serialized = json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False) + "\n"
    report_path.write_text(serialized, encoding="utf-8")
    if extra is not None:
        extra.parent.mkdir(parents=True, exist_ok=True)
        extra.write_text(serialized, encoding="utf-8")
    return report_path


def check_batch_files(out_dir: Path, steps: list[dict], junit: dict, runtime: dict,
                      *, require_web: bool = True) -> list[str]:
    """Recheck evidence against paths and digests captured in this fresh workspace."""
    errors = []

    def check(path: Path, recorded_path: str | None, recorded_hash: str | None) -> None:
        if (str(path) != recorded_path or not path.resolve().is_relative_to(out_dir)
                or not path.is_file() or sha256_file(path) != recorded_hash):
            errors.append(f"missing, foreign or changed evidence: {path}")

    profiles = EXPECTED_CTEST_COUNTS if require_web else {}
    if junit.keys() != profiles.keys():
        errors.append(f"unexpected JUnit profiles: {sorted(junit)}")
    for profile in profiles:
        stats = junit.get(profile) or {}
        check(out_dir / "junit" / f"{profile}.xml", stats.get("junit_path"), stats.get("junit_sha256"))
    if runtime["enabled"]:
        check(out_dir / "runtime2d-integration/verify_report.json",
              runtime.get("report_path"), runtime.get("report_sha256"))
    for step in steps:
        for command in step["commands"]:
            if command["cwd"] != str(out_dir / "src"):
                errors.append(f"foreign source directory: {command['cwd']}")
            name = command["step"]
            if step["name"] == "android-ndk":
                name = f"android_ndk_{name}"
            elif step["name"] == "wasm-2d":
                name = f"wasm-2d_{name}"
            check(out_dir / "logs" / f"{name}.log", command["log"], command["log_sha256"])
    return errors


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--source", type=Path, default=REPO_ROOT, help="Source GameEngine directory (default: repo root)")
    parser.add_argument("--output", type=Path, default=None, help="Fresh out-of-tree workspace directory")
    parser.add_argument("--report", type=Path, default=None, help="Optional extra path to copy clean_build_report.json")
    parser.add_argument("--toolchain-root", type=Path, default=None, help="Override NOVA_TOOLCHAIN_ROOT")
    parser.add_argument("--jobs", type=int, default=int(os.environ.get("NOVA_BUILD_PARALLEL_LEVEL", "4")),
                        help="Parallel build jobs (default: 4)")
    parser.add_argument(
        "--with-runtime2d-integration",
        action="store_true",
        help="Also build and run engine/runtime_2d/verify.py (real daScript + RmlUi + WASM/Chrome WebGL2) inside the clean copy",
    )
    parser.add_argument(
        "--skip-runtime2d-chrome",
        action="store_true",
        help="Pass --skip-chrome to engine/runtime_2d/verify.py (requires --with-runtime2d-integration)",
    )
    parser.add_argument(
        "--with-android-ndk",
        action="store_true",
        help="Also run an optional Android NDK arm64-v8a engine build check inside the clean copy",
    )
    parser.add_argument(
        "--android-ndk",
        type=Path,
        default=None,
        help="Android NDK root for --with-android-ndk or --target android",
    )
    parser.add_argument("--target", help="Isolated backend build only: web, windows, android or ios")
    parser.add_argument("--backend", help="RFC-0014 backend, required for --target android")
    parser.add_argument("--vma-include", type=Path, help="Android Vulkan directory containing vk_mem_alloc.h")
    args = parser.parse_args(argv)
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    profile = None
    if args.target is not None:
        try:
            profile = runpy.run_path(str(REPO_ROOT / "ci/check_ctest.py"))["target_profile"](
                args.target, args.backend)
        except ValueError as exc:
            parser.error(str(exc))
        if args.with_android_ndk or args.with_runtime2d_integration:
            parser.error("--target selects a standalone graphics build, omit --with-* gates")
        if args.toolchain_root is not None and args.target != "web":
            parser.error("--toolchain-root is only used by Web, use --android-ndk for Android")
    elif args.backend is not None:
        parser.error("--backend requires --target")
    if args.vma_include is not None and args.backend != "Vulkan":
        parser.error("--vma-include requires --target android --backend Vulkan")
    if args.skip_runtime2d_chrome and not args.with_runtime2d_integration:
        parser.error("--skip-runtime2d-chrome requires --with-runtime2d-integration")
    if args.android_ndk is not None and not args.with_android_ndk and args.target != "android":
        parser.error("--android-ndk requires --with-android-ndk or --target android")
    if args.with_android_ndk:
        try:
            ndk_env = dict(os.environ)
            if args.toolchain_root:
                ndk_env["NOVA_TOOLCHAIN_ROOT"] = str(args.toolchain_root)
            ndk_toolchain = resolve_android_ndk_toolchain(args.android_ndk, ndk_env)
        except RuntimeError as exc:
            parser.error(str(exc))

    source_root = args.source.resolve(strict=True)
    if args.output is None:
        stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        out_dir = (Path(tempfile.gettempdir()) / f"nova-clean-build-{stamp}").resolve()
    else:
        out_dir = args.output.resolve()

    ensure_out_of_tree(out_dir, source_root)
    if out_dir.exists() and any(out_dir.iterdir()):
        parser.error(f"refusing to reuse non-empty output directory: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    started_utc = datetime.now(timezone.utc).isoformat()
    wall_start = time.monotonic()

    tmp_dir = out_dir / "tmp"
    log_dir = out_dir / "logs"
    junit_dir = out_dir / "junit"
    clean_src = out_dir / "src"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    log_dir.mkdir(parents=True, exist_ok=True)
    junit_dir.mkdir(parents=True, exist_ok=True)

    print(f"[clean-build] copying clean source from {source_root} -> {clean_src}", flush=True)
    source_summary, clean_hashes = copy_clean_source(source_root, clean_src)
    print(
        f"[clean-build] copied {source_summary['file_count']} files "
        f"(sha256={source_summary['combined_sha256'][:16]}..., excluded={source_summary['excluded_count']})",
        flush=True,
    )

    if profile:
        record = build_graphics_archive(args, profile, out_dir, clean_src)
        clean = check_source_after_build(clean_src, clean_hashes, source_summary)
        errors = check_batch_files(out_dir, [record], {}, {"enabled": False}, require_web=False)
        ok = clean and record["status"] == "pass" and not errors
        report = {"schema_version": 1, "scope": "backend-archive-only", "ok": ok,
                  "started_utc": started_utc, "finished_utc": datetime.now(timezone.utc).isoformat(),
                  "source_tree": source_summary, "graphics": record, "evidence_errors": errors,
                  "device_tested": False}
        path = write_report(out_dir, report, args.report)
        print(f"[clean-build] {args.target}/{profile[1]} {'PASS' if ok else 'FAIL'} "
              f"{record.get('error', '')} report={path}", flush=True)
        return 0 if ok else 1

    try:
        env, em_dir, toolchain_info = resolve_toolchain(args.toolchain_root, tmp_dir)
    except RuntimeError as exc:
        parser.error(str(exc))
    fallback_em_cache = Path(toolchain_info["em_cache_seed"]) if toolchain_info.get("em_cache_seed") else None

    steps: list[dict] = []
    junit_summary: dict[str, dict | None] = {}
    all_ok = True

    # The builder tests also link WASM. Keep their writes out of the SDK
    # installation and the subsequent clean CMake builds.
    python_cache = out_dir / "python-em-cache"
    seed_isolated_em_cache(em_dir, python_cache, fallback_seed=fallback_em_cache,
                           explicit_seed=env.get("NOVA_EM_CACHE_SEED", "").strip())
    python_env = dict(env, EM_CACHE=str(python_cache))
    python_gates = [
        ("check_docs", [sys.executable, "-B", "scripts/check_docs.py"], False),
        ("scripts_unittest", [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py", "-v"], True),
        ("project_builder_unittest", [sys.executable, "-B", "-m", "unittest", "discover", "-s", "tools/project_builder", "-p", "test_*.py", "-v"], True),
        ("final_review_unittest", [sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests/final-review", "-p", "test_*.py", "-v"], True),
        ("ci_perf_gate_unittest", [sys.executable, "-B", "-m", "unittest", "discover", "-s", "ci", "-p", "test_*.py", "-v"], True),
        ("perf_regression_gate_self_test", [
            sys.executable, "-B", "ci/perf_regression_gate.py",
            "--self-test",
            "--baseline", "ci/perf_baseline.json",
            "--report-json", str(log_dir / "perf_gate_self_test.json"),
            "--report-md", str(log_dir / "perf_gate_self_test.md"),
        ], False),
    ]
    for name, argv, is_unittest in python_gates:
        print(f"[clean-build] running {name} ...", flush=True)
        res = run_command(log_dir / f"{name}.log", name, argv, clean_src, python_env)
        step_entry: dict = {
            "name": name,
            "status": "pass" if res["exit_code"] == 0 else "fail",
            "seconds": res["seconds"],
            "commands": [res],
        }
        if is_unittest:
            ut = parse_unittest_log(Path(res["log"]))
            step_entry["unittest"] = ut
            if not ut["ok"]:
                step_entry["status"] = "fail"
                step_entry["error"] = f"{name} did not report passing unittest summary"
        elif res["exit_code"] != 0:
            step_entry["error"] = f"{name} exited {res['exit_code']} (see {res['log']})"
        if step_entry["status"] != "pass":
            all_ok = False
        steps.append(step_entry)
        print(f"[clean-build] {name}: {step_entry['status']} ({step_entry['seconds']}s)", flush=True)

    for profile, build_name, em_cache in (
        ("wasm-2d", "b-wasm", out_dir / "em-cache"),
    ):
        print(f"[clean-build] running {profile} ...", flush=True)
        step_entry, jstats = run_profile(
            profile=profile,
            clean_src=clean_src,
            build_dir=out_dir / build_name,
            junit_path=junit_dir / f"{profile}.xml",
            log_dir=log_dir,
            env=env,
            em_dir=em_dir,
            jobs=args.jobs,
            em_cache_dir=em_cache,
            fallback_em_cache_seed=fallback_em_cache,
        )
        steps.append(step_entry)
        junit_summary[profile] = jstats
        if step_entry["status"] != "pass":
            all_ok = False
        count_str = f"{jstats['passed']}/{jstats['expected']}" if jstats else "n/a"
        print(f"[clean-build] {profile}: {step_entry['status']} (ctest={count_str}, {step_entry['seconds']}s)", flush=True)

    runtime2d_summary: dict = {"enabled": False, "status": "not_requested"}
    if args.with_runtime2d_integration:
        print("[clean-build] running runtime2d_integration (real daScript + RmlUi + WASM/WebGL2) ...", flush=True)
        rt2d_step, runtime2d_summary = run_runtime2d_integration(
            clean_src=clean_src,
            rt2d_out=out_dir / "runtime2d-integration",
            log_dir=log_dir,
            env=env,
            em_dir=em_dir,
            skip_chrome=args.skip_runtime2d_chrome,
            fallback_em_cache_seed=fallback_em_cache,
        )
        steps.append(rt2d_step)
        if rt2d_step["status"] != "pass":
            all_ok = False
        print(
            f"[clean-build] runtime2d_integration: {rt2d_step['status']} "
            f"(wasm={runtime2d_summary.get('wasm_tests')}, gl={runtime2d_summary.get('wasm_webgl2_gpu')}, "
            f"{rt2d_step['seconds']}s)",
            flush=True,
        )

    android_ndk_summary: dict = {"enabled": False, "status": "not_requested"}
    if args.with_android_ndk:
        print("[clean-build] running android-ndk arm64-v8a build check ...", flush=True)
        ndk_step, android_ndk_summary = run_android_ndk_build(
            clean_src=clean_src,
            build_dir=out_dir / "b-android-arm64",
            log_dir=log_dir,
            env=env,
            ndk_toolchain=ndk_toolchain,
            jobs=args.jobs,
        )
        steps.append(ndk_step)
        if ndk_step["status"] != "pass":
            all_ok = False
        print(
            f"[clean-build] android-ndk: {ndk_step['status']} "
            f"(abi={android_ndk_summary.get('abi')}, {ndk_step['seconds']}s)",
            flush=True,
        )

    # Verify clean source tree remained untouched during all builds and tests.
    if not check_source_after_build(clean_src, clean_hashes, source_summary):
        all_ok = False
    evidence_errors = check_batch_files(out_dir, steps, junit_summary, runtime2d_summary)
    if evidence_errors:
        all_ok = False

    report = {
        "schema_version": 1,
        "scope": "offline-2d-adr-0021",
        "ok": all_ok,
        "started_utc": started_utc,
        "finished_utc": datetime.now(timezone.utc).isoformat(),
        "total_seconds": round(time.monotonic() - wall_start, 3),
        "host": {
            "node": platform.node(),
            "platform": platform.platform(),
            "machine": platform.machine(),
            "python": sys.version.split()[0],
            "cpu_count": os.cpu_count(),
        },
        "toolchain": toolchain_info,
        "source_tree": source_summary,
        "evidence_errors": evidence_errors,
        "junit": junit_summary,
        "runtime2d_integration": runtime2d_summary,
        "android_ndk": android_ndk_summary,
        "steps": steps,
    }

    report_path = write_report(out_dir, report, args.report)

    print(
        f"[clean-build] {'PASS' if all_ok else 'FAIL'} "
        f"files={source_summary['file_count']} "
        f"sha256={source_summary['combined_sha256'][:16]} "
        f"wasm={junit_summary['wasm-2d']['passed'] if junit_summary.get('wasm-2d') else 0}/{EXPECTED_CTEST_COUNTS['wasm-2d']} "
        f"rt2d={runtime2d_summary['status']} "
        f"android={android_ndk_summary['status']} "
        f"clean_after={source_summary['post_run_clean']} "
        f"total={report['total_seconds']}s "
        f"report={report_path}",
        flush=True,
    )
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
