#!/usr/bin/env python3
"""N02 Windows x64 MSVC Core CTest & Sanitizer Probe Runner (ADR-0024).

Builds and runs the standalone Windows x64 MSVC C++20 core test suite
(Foundation, Memory, Handle, Scene, VFX) under /W4 /WX in Release and Debug,
runs 5-dimension checks (Normal, Boundary, Failure, Recovery, Real Perf),
and honestly probes MSVC /fsanitize=address runtime availability & LIVE
negative sanitizer defects (OOB/UAF/invalid-handle/leak).

Does NOT touch root CMakeLists.txt, CMakePresets.json, ci/check_ctest.py,
tests/final-review/, or engine/. Out-of-tree --output is mandatory.
"""
from __future__ import annotations

import argparse
import collections
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_VCVARS = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
DEFAULT_SDK_VERSION = "10.0.22621.0"
ASAN_DLL_RELEASE = "clang_rt.asan_dynamic-x86_64.dll"
ASAN_DLL_DEBUG = "clang_rt.asan_dbg_dynamic-x86_64.dll"

CORE_EXECUTABLES = (
    "nova_native_foundation_tests",
    "nova_native_handle_tests",
    "nova_native_container_san_tests",
    "nova_native_scene_tests",
    "nova_native_vfx_data_tests",
    "nova_native_vfx_purity_probe",
    "nova_native_san_probe",
)

BASE_CTEST_NAMES = (
    "nova_native_foundation_tests",
    "nova_native_handle_tests",
    "nova_native_container_san_tests",
    "nova_native_scene_tests",
    "nova_native_vfx_data_tests",
    "nova_native_vfx_purity_probe",
    "nova_native_san_probe_clean",
    "nova_native_probe_invalid_handle",
    "nova_native_probe_leak_nova",
)

ASAN_DEFECTS = {
    "oob_heap": "heap-buffer-overflow",
    "oob_stack": "stack-buffer-overflow",
    "uaf_heap": "heap-use-after-free",
    "uaf_nova": "heap-use-after-free",
}

ASAN_CTEST_NAMES = (
    *BASE_CTEST_NAMES,
    "nova_native_probe_asan_oob_heap",
    "nova_native_probe_asan_oob_stack",
    "nova_native_probe_asan_uaf_heap",
    "nova_native_probe_asan_uaf_nova",
)

DIMENSION_PREFIXES = (
    "DIM_NORMAL",
    "DIM_BOUNDARY",
    "DIM_FAILURE",
    "DIM_RECOVERY",
    "DIM_PERF",
)

STL_VIOLATION_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|launder|numeric_limits|"
    r"void_t|true_type|false_type|bool_constant|conditional_t|enable_if_t|"
    r"is_copy_constructible_v|is_copy_assignable_v|is_move_constructible_v|"
    r"is_nothrow_move_constructible_v|is_nothrow_move_assignable_v|is_nothrow_destructible_v|"
    r"is_trivially_copyable_v|is_convertible_v)\b)|"
    r"#\s*include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|functional|optional|variant|iostream|sstream|fstream|random|"
    r"deque|list|queue|stack|thread|mutex|condition_variable|chrono|regex)>",
    re.M,
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_stl_purity(paths: list[Path] | None = None) -> dict:
    targets = paths if paths is not None else [HERE / "native_san_probe.cpp"]
    checked = []
    for path in targets:
        text = path.read_text(encoding="utf-8")
        hit = STL_VIOLATION_RE.search(text)
        require(hit is None, f"ADR-0012 STL violation in {path.name}: {hit.group(0) if hit else ''}")
        rel = path.relative_to(ROOT).as_posix() if path.resolve().is_relative_to(ROOT) else path.name
        checked.append({"file": rel, "sha256": sha256_file(path)})
    return {"files": checked, "violations": 0}


def verify_pe_x64(path: Path, expect_asan_dll: bool | None = None, debug_asan: bool = False) -> dict:
    require(path.is_file(), f"missing binary: {path}")
    data = path.read_bytes()
    require(len(data) >= 64 and data[:2] == b"MZ", f"{path.name}: missing MZ header")
    offset = int.from_bytes(data[60:64], "little")
    require(offset + 26 <= len(data), f"{path.name}: truncated PE header")
    pe = data[offset : offset + 26]
    is_pe64 = (
        pe[:6] == b"PE\0\0\x64\x86"
        and pe[24:26] == b"\x0b\x02"
        and (int.from_bytes(pe[22:24], "little") & 0x2002) == 2
    )
    require(is_pe64, f"{path.name}: not a PE32+ x64 executable")
    dll_name = ASAN_DLL_DEBUG if debug_asan else ASAN_DLL_RELEASE
    has_asan_dll = dll_name.lower().encode("ascii") in data.lower()
    if expect_asan_dll is not None:
        require(
            has_asan_dll == expect_asan_dll,
            f"{path.name}: expected {dll_name} linkage={expect_asan_dll}, got {has_asan_dll}",
        )
    return {
        "file": path.name,
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "arch": "PE32+ x64 (0x8664)",
        "asan_dll_linked": has_asan_dll,
    }


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def parse_clean_probe(text: str, label: str) -> dict:
    lines = [ln.strip() for ln in text.replace("\r", "").splitlines() if ln.strip()]
    require("AddressSanitizer" not in text and "LeakSanitizer" not in text, f"[{label}] sanitizer error in clean run")
    dims: dict[str, dict[str, str]] = {}
    for prefix in DIMENSION_PREFIXES:
        line = next((ln for ln in lines if ln.startswith(prefix + " ")), None)
        require(line is not None, f"[{label}] missing {prefix} line in clean probe output")
        kv = parse_kv(line)
        require(kv.get("failures") == "0", f"[{label}] non-zero failure in {prefix}: {line}")
        require(int(kv.get("checks", "0")) > 0, f"[{label}] zero checks in {prefix}: {line}")
        require(
            kv.get("active_count") == "0" and kv.get("active_bytes") == "0",
            f"[{label}] memory leak detected in {prefix}: {line}",
        )
        dims[prefix] = kv

    pass_line = next((ln for ln in lines if ln.startswith("NATIVE_SAN_PROBE_PASS ")), None)
    require(pass_line is not None, f"[{label}] missing NATIVE_SAN_PROBE_PASS summary")
    summary = parse_kv(pass_line)
    require(
        summary.get("mode") == "clean"
        and summary.get("dims") == "5"
        and summary.get("failures") == "0"
        and summary.get("leaks") == "0"
        and summary.get("crt_leaks") == "0"
        and re.fullmatch(r"[0-9a-f]{16}", summary.get("overall_hash", "") or "") is not None,
        f"[{label}] invalid clean probe summary: {pass_line}",
    )
    dim_check_sum = sum(int(d["checks"]) for d in dims.values())
    require(dim_check_sum == int(summary["checks"]), f"[{label}] check total mismatch")

    perf = dims["DIM_PERF"]
    perf_numbers = {}
    for key in ("alloc_us", "scene_us", "vfx_us", "total_us"):
        val = float(perf[key])
        require(math.isfinite(val) and val >= 0.0, f"[{label}] invalid perf timing {key}={perf[key]}")
        perf_numbers[key] = val
    for key in ("alloc_ops", "scene_ops", "vfx_steps"):
        ival = int(perf[key])
        require(ival > 0, f"[{label}] invalid perf op count {key}={perf[key]}")
        perf_numbers[key] = ival

    return {
        "dimensions": dims,
        "summary": summary,
        "perf": perf_numbers,
        "overall_hash": summary["overall_hash"],
        "checks": int(summary["checks"]),
    }


def validate_negative_probe(mode: str, code: int, text: str) -> dict:
    require("NOVA_DEFECT_NOT_CAUGHT" not in text, f"{mode}: defect was not caught (exit={code})")
    if mode in ASAN_DEFECTS:
        expected = ASAN_DEFECTS[mode]
        errors = re.findall(r"ERROR: AddressSanitizer: (\S+)", text)
        require(
            code == 86
            and errors == [expected]
            and f"SUMMARY: AddressSanitizer: {expected} " in text
            and "native_san_probe.cpp:" in text
            and "ABORTING" in text,
            f"{mode}: missing LIVE ASan {expected} diagnostic (exit={code})",
        )
        matched = next((ln.strip() for ln in text.splitlines() if f"ERROR: AddressSanitizer: {expected}" in ln), expected)
        return {"status": "LIVE", "exit_code": code, "expected_error": expected, "diagnostic": matched}
    if mode == "invalid_handle":
        require(
            code == 87 and "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=4/4 leaks=0" in text,
            f"invalid_handle: expected exit=87 and 4/4 rejection (exit={code})",
        )
        return {"status": "LIVE", "exit_code": code, "diagnostic": "rejected=4/4 leaks=0"}
    if mode == "leak_nova":
        require(
            code == 88 and "NOVA_NATIVE_LEAK_DETECTED kind=nova_heap active_count=1 active_bytes=256" in text,
            f"leak_nova: expected exit=88 and Nova heap leak detection (exit={code})",
        )
        return {"status": "LIVE", "exit_code": code, "diagnostic": "active_count=1 active_bytes=256"}
    if mode == "leak_raw_debug":
        require(
            code == 89 and "NOVA_NATIVE_RAW_LEAK_PROBE allocated=128 crt_diff_detected=1" in text,
            f"leak_raw_debug: expected exit=89 and CRT debug heap leak detection (exit={code})",
        )
        return {"status": "LIVE", "exit_code": code, "diagnostic": "crt_diff_detected=1"}
    raise ValueError(f"unknown negative probe mode: {mode}")


def validate_junit(junit_path: Path, expected_names: tuple[str, ...]) -> dict:
    require(junit_path.is_file(), f"missing JUnit report: {junit_path}")
    root = ET.parse(junit_path).getroot()
    require(root.tag == "testsuite" and root.find(".//testsuite") is None, "expected single CTest testsuite")
    cases = root.findall("testcase")
    names = [c.attrib["name"] for c in cases]
    counts = collections.Counter(names)
    expected_set = set(expected_names)
    missing = sorted(expected_set - counts.keys())
    extra = sorted(counts.keys() - expected_set)
    dups = sorted(n for n, cnt in counts.items() if cnt != 1)
    require(not (missing or extra or dups), f"CTest inventory mismatch missing={missing} extra={extra} dups={dups}")
    for field in ("tests", "failures", "errors", "skipped", "disabled"):
        if field in root.attrib:
            want = str(len(expected_names) if field == "tests" else 0)
            require(root.get(field) == want, f"JUnit {field}={root.get(field)!r}, expected {want}")
    case_times: dict[str, float] = {}
    for case in cases:
        require(
            case.get("status") == "run"
            and not any(case.find(tag) is not None for tag in ("skipped", "failure", "error")),
            f"{case.get('name')}: failed or did not run",
        )
        case_times[case.attrib["name"]] = float(case.get("time", "0"))
    return {
        "file": junit_path.name,
        "tests": len(cases),
        "failures": 0,
        "errors": 0,
        "skipped": 0,
        "cases": case_times,
    }


def capture_msvc_env(vcvars_path: Path, sdk_version: str) -> dict[str, str]:
    require(sys.platform == "win32", "Windows x64 MSVC runner requires win32 host")
    if os.environ.get("VSCMD_ARG_TGT_ARCH") == "x64" and shutil.which("cl.exe"):
        env = dict(os.environ)
        # Windows os.environ enumerates uppercase keys, unlike vcvars64's set output.
        env["VCToolsInstallDir"] = env.pop("VCTOOLSINSTALLDIR", "")
    else:
        require(vcvars_path.is_file(), f"missing vcvars64.bat: {vcvars_path}")
        import tempfile

        def _run_vcvars(sdk_arg: str) -> subprocess.CompletedProcess:
            with tempfile.TemporaryDirectory() as tmp:
                bat = Path(tmp) / "capture_msvc.cmd"
                bat.write_text(
                    f'@echo off\r\ncall "{vcvars_path}"{sdk_arg} >nul\r\nif errorlevel 1 exit /b %errorlevel%\r\nset\r\n',
                    encoding="ascii",
                )
                return subprocess.run(
                    ["cmd", "/d", "/c", str(bat)],
                    stdin=subprocess.DEVNULL,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    timeout=240,
                )

        sdk_arg = f" {sdk_version}" if sdk_version else ""
        proc = _run_vcvars(sdk_arg)
        if proc.returncode != 0 and sdk_version:
            proc = _run_vcvars("")
        require(proc.returncode == 0, f"vcvars64.bat failed (exit={proc.returncode}): {proc.stderr or proc.stdout}")
        env = {}
        for line in proc.stdout.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                if k:
                    env["PATH" if k.upper() == "PATH" else k] = v
    require(env.get("VSCMD_ARG_TGT_ARCH") == "x64", "MSVC environment is not x64 (VSCMD_ARG_TGT_ARCH != x64)")
    cl_path = shutil.which("cl.exe", path=env.get("PATH"))
    require(cl_path is not None and bool(env.get("VCToolsInstallDir")), "cl.exe or VCToolsInstallDir missing")
    for var in ("CL", "_CL_", "LINK", "_LINK_", "ASAN_SAVE_DUMPS"):
        env.pop(var, None)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def probe_asan_runtime(asan_root: Path, out: Path, env: dict[str, str], execute_fn) -> dict:
    lib_dir = asan_root / "lib/x64"
    bin_dir = asan_root / "bin/Hostx64/x64"
    required = {
        "dll_release": bin_dir / ASAN_DLL_RELEASE,
        "symbolizer": bin_dir / "llvm-symbolizer.exe",
        "import_lib": lib_dir / "clang_rt.asan_dynamic-x86_64.lib",
        "thunk_lib": lib_dir / "clang_rt.asan_dynamic_runtime_thunk-x86_64.lib",
        "vcasan_lib": lib_dir / "vcasan.lib",
    }
    missing = [str(p) for p in required.values() if not p.is_file()]
    if not missing:
        return {
            "status": "AVAILABLE",
            "asan_root": str(asan_root),
            "files": {k: {"path": str(p), "sha256": sha256_file(p)} for k, p in required.items()},
            "missing_files": [],
        }

    # Honestly compile+link a minimal /fsanitize=address probe to capture the real compiler/linker error.
    probe_dir = out / "asan_availability_probe"
    probe_dir.mkdir(parents=True, exist_ok=True)
    probe_src = probe_dir / "probe_min.cpp"
    probe_src.write_text("int main() { return 0; }\n", encoding="ascii")
    cl_exe = shutil.which("cl.exe", path=env.get("PATH"))
    require(cl_exe is not None, "cl.exe not found during ASan availability probe")
    rc, text = execute_fn(
        "probe-asan-availability",
        [
            cl_exe,
            "/nologo",
            "/std:c++20",
            "/W4",
            "/WX",
            "/MD",
            "/Zi",
            "/fsanitize=address",
            str(probe_src),
            f"/Fd:{probe_dir / 'probe_min.pdb'}",
            f"/Fe:{probe_dir / 'probe_min.exe'}",
            "/link",
            "/INCREMENTAL:NO",
            "/DEBUG:FULL",
        ],
        probe_dir,
        env,
    )
    diag_line = next(
        (ln.strip() for ln in text.splitlines() if "LNK" in ln or "error" in ln.lower() or "fatal" in ln.lower()),
        text.strip()[:300],
    )
    return {
        "status": "BLOCKED",
        "asan_root": str(asan_root),
        "missing_files": missing,
        "probe_compile_exit": rc,
        "probe_diagnostic": diag_line,
        "reason": "MSVC x64 AddressSanitizer runtime libraries/DLL missing from selected root; LIVE ASan not claimed.",
    }


def run_suite(
    out: Path,
    vcvars_path: Path,
    sdk_version: str,
    asan_root_arg: Path | None,
    configs: list[str],
    jobs: int,
    require_asan: bool,
    report: dict,
) -> None:
    report["purity"] = check_stl_purity()
    env = capture_msvc_env(vcvars_path, sdk_version)
    env["TEMP"] = str(out)
    env["TMP"] = str(out)

    cl_exe = shutil.which("cl.exe", path=env.get("PATH"))
    cmake_exe = shutil.which("cmake", path=env.get("PATH"))
    ninja_exe = shutil.which("ninja", path=env.get("PATH"))
    ctest_exe = shutil.which("ctest", path=env.get("PATH"))
    require(all((cl_exe, cmake_exe, ninja_exe, ctest_exe)), "requires cl.exe, cmake, ninja, and ctest")

    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    def execute(name: str, command: list[str], cwd: Path, run_env: dict[str, str], timeout: int = 900) -> tuple[int, str]:
        log_path = logs_dir / f"{name}.log"
        t0 = time.monotonic()
        proc = subprocess.run(
            command,
            cwd=str(cwd),
            env=run_env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
        )
        elapsed = time.monotonic() - t0
        try:
            text = proc.stdout.decode("utf-8")
        except UnicodeDecodeError:
            text = proc.stdout.decode("gbk", errors="replace")
        log_path.write_text(
            f"$ {subprocess.list2cmdline(command)}\ncwd={cwd}\nexit={proc.returncode}\nelapsed_s={elapsed:.3f}\n\n{text}",
            encoding="utf-8",
        )
        report["commands"].append(
            {
                "name": name,
                "argv": command,
                "exit_code": proc.returncode,
                "elapsed_s": round(elapsed, 3),
                "log": f"logs/{log_path.name}",
                "sha256": sha256_file(log_path),
            }
        )
        return proc.returncode, text

    _, cl_banner = execute("version-cl", [cl_exe], out, env, timeout=30)
    _, cmake_ver = execute("version-cmake", [cmake_exe, "--version"], out, env, timeout=30)
    report["toolchain"] = {
        "cl": cl_exe,
        "cl_banner": next((ln.strip() for ln in cl_banner.splitlines() if ln.strip()), ""),
        "cmake": cmake_exe,
        "cmake_version": next((ln.strip() for ln in cmake_ver.splitlines() if ln.strip()), ""),
        "ninja": ninja_exe,
        "ctest": ctest_exe,
        "vc_tools_install_dir": env.get("VCToolsInstallDir", ""),
        "arch": env.get("VSCMD_ARG_TGT_ARCH", ""),
    }

    baseline_hash: str | None = None
    report["configs"] = {}

    for cfg in configs:
        cfg_key = cfg.lower()
        build_dir = out / f"build_{cfg_key}"
        junit_path = out / f"ctest_{cfg_key}.xml"

        rc, txt = execute(
            f"configure-{cfg_key}",
            [
                cmake_exe,
                "-S",
                str(HERE),
                "-B",
                str(build_dir),
                "-G",
                "Ninja",
                f"-DCMAKE_BUILD_TYPE={cfg}",
                "-DBUILD_TESTING=ON",
                "-DNOVA_NATIVE_ENABLE_ASAN=OFF",
            ],
            out,
            env,
        )
        require(rc == 0, f"CMake configure failed for {cfg}: see logs/configure-{cfg_key}.log")

        rc, txt = execute(
            f"build-{cfg_key}",
            [cmake_exe, "--build", str(build_dir), "--parallel", str(jobs)],
            out,
            env,
            timeout=1200,
        )
        require(rc == 0, f"CMake build failed for {cfg}: see logs/build-{cfg_key}.log")

        bin_dir = build_dir / "bin"
        binaries = {}
        for target_name in CORE_EXECUTABLES:
            binaries[target_name] = verify_pe_x64(bin_dir / f"{target_name}.exe", expect_asan_dll=False)

        rc, txt = execute(
            f"ctest-{cfg_key}",
            [
                ctest_exe,
                "--test-dir",
                str(build_dir),
                "--output-on-failure",
                "--no-tests=error",
                "--output-junit",
                str(junit_path),
            ],
            out,
            env,
            timeout=300,
        )
        require(rc == 0, f"CTest failed for {cfg}: see logs/ctest-{cfg_key}.log")
        junit_info = validate_junit(junit_path, BASE_CTEST_NAMES)

        probe_exe = str(bin_dir / "nova_native_san_probe.exe")
        rc, txt = execute(f"probe-clean-{cfg_key}", [probe_exe, "clean"], bin_dir, env)
        require(rc == 0, f"Clean 5-dim probe failed in {cfg} (exit={rc})")
        clean_info = parse_clean_probe(txt, cfg)
        if baseline_hash is None:
            baseline_hash = clean_info["overall_hash"]
        else:
            require(
                clean_info["overall_hash"] == baseline_hash,
                f"5-dim overall_hash mismatch between {cfg} ({clean_info['overall_hash']}) and baseline ({baseline_hash})",
            )

        negatives = {}
        for neg_mode in ("invalid_handle", "leak_nova"):
            rc_n, txt_n = execute(f"probe-{neg_mode}-{cfg_key}", [probe_exe, neg_mode], bin_dir, env)
            negatives[neg_mode] = validate_negative_probe(neg_mode, rc_n, txt_n)
        if cfg_key == "debug":
            rc_raw, txt_raw = execute("probe-leak_raw-debug", [probe_exe, "leak_raw"], bin_dir, env)
            negatives["leak_raw_debug"] = validate_negative_probe("leak_raw_debug", rc_raw, txt_raw)

        report["configs"][cfg_key] = {
            "build_type": cfg,
            "binaries": binaries,
            "ctest": junit_info,
            "five_dimensions": clean_info,
            "negative_probes": negatives,
        }

    # Honest MSVC /fsanitize=address runtime probe
    asan_root = (
        asan_root_arg.resolve()
        if asan_root_arg is not None
        else Path(env["VCToolsInstallDir"]).resolve()
    )
    asan_check = probe_asan_runtime(asan_root, out, env, execute)
    if asan_check["status"] != "AVAILABLE":
        report["asan"] = asan_check
        if require_asan:
            raise RuntimeError(
                f"MSVC x64 ASan runtime BLOCKED (--require-asan set): {asan_check.get('probe_diagnostic', '')}"
            )
        return

    # Full LIVE MSVC /fsanitize=address build, CTest (13/13), clean 5-dim parity, and negative probes
    asan_build = out / "build_asan_release"
    asan_junit = out / "ctest_asan_release.xml"
    asan_bin = asan_build / "bin"

    rc, _ = execute(
        "configure-asan-release",
        [
            cmake_exe,
            "-S",
            str(HERE),
            "-B",
            str(asan_build),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DBUILD_TESTING=ON",
            "-DNOVA_NATIVE_ENABLE_ASAN=ON",
            f"-DNOVA_MSVC_ASAN_ROOT={asan_root}",
        ],
        out,
        env,
    )
    require(rc == 0, "CMake configure failed for ASan Release: see logs/configure-asan-release.log")

    rc, _ = execute(
        "build-asan-release",
        [cmake_exe, "--build", str(asan_build), "--parallel", str(jobs)],
        out,
        env,
        timeout=1200,
    )
    require(rc == 0, "CMake build failed for ASan Release: see logs/build-asan-release.log")

    shutil.copyfile(asan_root / "bin/Hostx64/x64" / ASAN_DLL_RELEASE, asan_bin / ASAN_DLL_RELEASE)
    asan_env = dict(
        env,
        ASAN_SYMBOLIZER_PATH=str(asan_root / "bin/Hostx64/x64/llvm-symbolizer.exe"),
        ASAN_OPTIONS="halt_on_error=1:abort_on_error=0:exitcode=86",
        PATH=f"{asan_bin};{asan_root / 'bin/Hostx64/x64'};{env.get('PATH', '')}",
    )

    asan_binaries = {}
    for target_name in CORE_EXECUTABLES:
        asan_binaries[target_name] = verify_pe_x64(asan_bin / f"{target_name}.exe", expect_asan_dll=True)

    probe_asan_exe = str(asan_bin / "nova_native_san_probe.exe")
    rc, txt = execute("probe-clean-asan", [probe_asan_exe, "clean"], asan_bin, asan_env)
    require(rc == 0, f"ASan clean 5-dim probe failed (exit={rc})")
    asan_clean = parse_clean_probe(txt, "ASan-Release")
    if baseline_hash is not None:
        require(
            asan_clean["overall_hash"] == baseline_hash,
            f"ASan 5-dim overall_hash ({asan_clean['overall_hash']}) != baseline ({baseline_hash})",
        )

    live_probes: dict[str, dict] = {}
    for defect_mode in (*ASAN_DEFECTS.keys(), "invalid_handle", "leak_nova"):
        rc_d, txt_d = execute(f"probe-asan-{defect_mode}", [probe_asan_exe, defect_mode], asan_bin, asan_env)
        live_probes[defect_mode] = validate_negative_probe(defect_mode, rc_d, txt_d)

    # Honest LSan probe on MSVC Windows x64 ASan (never fake LSan support if unsupported on Windows!)
    lsan_env = dict(asan_env, ASAN_OPTIONS="detect_leaks=1:halt_on_error=1:abort_on_error=0:exitcode=86")
    rc_lsan, txt_lsan = execute("probe-asan-lsan-raw", [probe_asan_exe, "leak_raw"], asan_bin, lsan_env)
    if rc_lsan != 0 and "LeakSanitizer: detected memory leaks" in txt_lsan:
        lsan_probe = {
            "status": "LIVE",
            "exit_code": rc_lsan,
            "diagnostic": next(
                (ln.strip() for ln in txt_lsan.splitlines() if "LeakSanitizer" in ln),
                "LeakSanitizer: detected memory leaks",
            ),
        }
    else:
        lsan_diag = next(
            (ln.strip() for ln in txt_lsan.splitlines() if "detect_leaks" in ln or "LeakSanitizer" in ln),
            txt_lsan.strip().splitlines()[0] if txt_lsan.strip() else f"exit={rc_lsan}",
        )
        lsan_probe = {
            "status": "UNSUPPORTED_ON_MSVC_WINDOWS",
            "exit_code": rc_lsan,
            "diagnostic": lsan_diag,
            "mitigation": "Covered LIVE by Nova HeapAllocator leak_nova (exit=88) and Debug CRT _CrtMemDifference leak_raw (exit=89).",
        }

    rc, _ = execute(
        "ctest-asan-release",
        [
            ctest_exe,
            "--test-dir",
            str(asan_build),
            "--output-on-failure",
            "--no-tests=error",
            "--output-junit",
            str(asan_junit),
        ],
        out,
        asan_env,
        timeout=300,
    )
    require(rc == 0, "CTest failed for ASan Release: see logs/ctest-asan-release.log")
    asan_junit_info = validate_junit(asan_junit, ASAN_CTEST_NAMES)

    report["asan"] = {
        "status": "LIVE",
        "asan_root": str(asan_root),
        "runtime_files": asan_check["files"],
        "binaries": asan_binaries,
        "ctest": asan_junit_info,
        "five_dimensions": asan_clean,
        "live_negative_probes": live_probes,
        "lsan_windows_probe": lsan_probe,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--output", type=Path, required=True, help="Fresh out-of-tree build & evidence directory")
    parser.add_argument("--vcvars", type=Path, default=DEFAULT_VCVARS, help="Path to MSVC x64 vcvars64.bat")
    parser.add_argument("--sdk-version", default=DEFAULT_SDK_VERSION, help="Optional Windows SDK version for vcvars64.bat")
    parser.add_argument(
        "--asan-root",
        type=Path,
        default=Path(os.environ["NOVA_MSVC_ASAN_ROOT"]) if os.environ.get("NOVA_MSVC_ASAN_ROOT") else None,
        help="MSVC toolset root containing lib/x64 and bin/Hostx64/x64 ASan runtime (default: VCToolsInstallDir)",
    )
    parser.add_argument("--configs", default="Release,Debug", help="Comma-separated MSVC CMake configs (default: Release,Debug)")
    parser.add_argument("--jobs", type=int, default=6, help="Parallel build jobs")
    parser.add_argument("--require-asan", action="store_true", help="Fail closed if x64 ASan runtime is absent/blocked")
    args = parser.parse_args(argv)

    out = args.output.resolve()
    if out.is_relative_to(ROOT) or (out.exists() and (not out.is_dir() or any(out.iterdir()))):
        parser.error("requires a fresh out-of-tree --output directory")
    configs = [c.strip() for c in args.configs.split(",") if c.strip()]
    if not configs or any(c not in ("Release", "Debug", "RelWithDebInfo") for c in configs):
        parser.error(f"invalid --configs: {args.configs}")

    out.mkdir(parents=True, exist_ok=True)
    report: dict = {
        "scope": "N02 Windows x64 MSVC Core CTest & Sanitizer Probe (ADR-0024)",
        "status": "FAIL",
        "commands": [],
    }
    try:
        run_suite(
            out=out,
            vcvars_path=args.vcvars,
            sdk_version=args.sdk_version,
            asan_root_arg=args.asan_root,
            configs=configs,
            jobs=args.jobs,
            require_asan=args.require_asan,
            report=report,
        )
        report["status"] = "PASS"
    except (RuntimeError, KeyError, ValueError, OSError, subprocess.SubprocessError) as exc:
        report["error"] = str(exc)

    summary_path = out / "summary.json"
    summary_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    asan_status = report.get("asan", {}).get("status", "NOT_RUN")
    print(f"{report['scope']} status={report['status']} asan={asan_status} {report.get('error', '')} {summary_path}")
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
