#!/usr/bin/env python3
"""Host contract & microbench runner for Android Vulkan swapchain retirement, semaphore reuse,
device-rebuild recovery, and TD-021 per-resource fence tracking (RFC-0017 section 3).

NOTE: Offline host contract tests verify the production state machine and RHI/TD-021 contracts;
they are NOT physical Vulkan 1.2/1.3 device passes.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
EXPECTED_SCOPE = "host_offline_contract_not_physical_vk12_13_device"
OWNED_CPP = (
    ROOT / "engine/rendering/rhi/backends/vulkan/vulkan_swapchain.inc",
    ROOT / "engine/rendering/rhi/backends/vulkan/vulkan_device.cpp",
    HERE / "test_swapchain_retirement.cpp",
    HERE / "android_vk_probe.cpp",
    HERE / "android_gles3_device_probe.cpp",
    HERE / "android_vk_compute_device_probe.cpp",
)
BANNED_STL_INCLUDE = re.compile(
    r"#\s*include\s*[<\"](?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|forward_list|queue|stack|"
    r"array|tuple|optional|variant|any|regex|chrono|thread|mutex|shared_mutex|future|"
    r"filesystem|format|span|ranges|numeric|iterator|iomanip|ostream|istream|streambuf|"
    r"locale|random|bitset|valarray|complex|exception|stdexcept|system_error|typeinfo|typeindex)[>\"]",
    re.I,
)
BANNED_STL_SYMBOL = re.compile(
    r"\bstd::(?:__\w+::)?(?:vector|basic_string|string|wstring|u16string|u32string|string_view|"
    r"map|unordered_map|set|unordered_set|deque|list|forward_list|queue|stack|array|tuple|"
    r"unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|regex|iostream|ostream|"
    r"istream|stringstream|istringstream|ostringstream|ifstream|ofstream|fstream|cout|cerr|cin)\b"
)
CPP_COMMENTS = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)
FORBIDDEN_HEADER_LEAK = re.compile(
    r"[/\\](?:vulkan[/\\]vulkan.*\.h|android[/\\]native_window\.h|windows\.h|"
    r"egl[/\\]egl.*\.h|gles[23][/\\]gl.*\.h)",
    re.I,
)
TESTS_LINE_RE = re.compile(
    r"^SWAPCHAIN_RETIREMENT_TESTS\s+checks=(\d+)\s+failures=(\d+)\s+leaks=(\d+)\s+scope=(\S+)\s*$"
)
BENCH_LINE_RE = re.compile(
    r"^SWAPCHAIN_RETIREMENT_BENCH\s+scope=(\S+)\b"
)
TD021_LINE_RE = re.compile(
    r"^TD021_BUFFER_SYNC\s+frames=(\d+)\s+global_idle_waits=(\d+)\s+"
    r"td021_idle_waits=(\d+)\s+td021_ring_disjoint_waits=(\d+)\s+td021_hazards_caught=(\d+)\s*$"
)
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_swapchain_tests"


def strip_cpp_comments(source: str) -> str:
    return CPP_COMMENTS.sub("", source)


def is_reparse_or_link(path: Path) -> bool:
    if path.is_symlink():
        return True
    isjunction = getattr(os.path, "isjunction", None)
    if callable(isjunction):
        try:
            return bool(isjunction(path))
        except OSError:
            return False
    return False


def validate_output_dir(raw_path: Path, clean: bool) -> Path:
    raw_str = str(raw_path)
    if not raw_str or "\x00" in raw_str:
        raise ValueError("--output path must be a non-empty valid path without NUL bytes")
    if is_reparse_or_link(raw_path):
        raise ValueError("--output must not be a symbolic link or junction")

    out = raw_path.resolve(strict=False)
    if out == out.parent or len(out.parts) <= 1:
        raise ValueError(f"--output must not be a filesystem root: {out}")
    if out == ROOT or out.is_relative_to(ROOT) or ROOT.is_relative_to(out):
        raise ValueError("--output must be strictly outside the repository and must not contain the repository")
    if is_reparse_or_link(out):
        raise ValueError("--output resolved path must not be a symbolic link or junction")
    if out.exists() and not out.is_dir():
        raise ValueError(f"--output exists and is not a directory: {out}")

    if out.exists():
        try:
            has_entries = any(out.iterdir())
        except OSError as exc:
            raise ValueError(f"cannot inspect --output directory {out}: {exc}") from exc
        if has_entries:
            if not clean:
                raise ValueError("--output must be a new or empty directory (or pass --clean)")
            if is_reparse_or_link(out):
                raise ValueError("--output must not be a symbolic link or junction")
            try:
                shutil.rmtree(out)
            except OSError as exc:
                raise ValueError(f"failed to clean --output directory {out}: {exc}") from exc
    return out


def validate_timeout(value: str) -> int:
    try:
        parsed = int(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("timeout must be an integer") from exc
    if parsed < 1 or parsed > 3600:
        raise argparse.ArgumentTypeError("timeout must be in [1, 3600] seconds")
    return parsed


def run(
    cmd: list[str],
    env: dict[str, str],
    log: Path,
    timeout: int = 240,
    cwd: Path | None = None,
) -> tuple[int, str]:
    if not cmd or any(not isinstance(arg, str) or not arg or "\x00" in arg for arg in cmd):
        msg = "INVALID_CMD: command arguments must be non-empty strings without NUL bytes"
        log.parent.mkdir(parents=True, exist_ok=True)
        log.write_text(msg + "\n", encoding="utf-8")
        return 2, msg
    if timeout < 1:
        msg = f"INVALID_TIMEOUT: timeout={timeout} must be >= 1"
        log.parent.mkdir(parents=True, exist_ok=True)
        log.write_text(msg + "\n", encoding="utf-8")
        return 2, msg

    cmd_display = subprocess.list2cmdline(cmd)
    log.parent.mkdir(parents=True, exist_ok=True)
    try:
        p = subprocess.run(
            cmd,
            env=env,
            cwd=str(cwd) if cwd is not None else None,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
            shell=False,
        )
        txt = p.stdout.decode("utf-8", errors="replace")
        log.write_text(f"$ {cmd_display}\nexit={p.returncode}\n\n{txt}", encoding="utf-8")
        return p.returncode, txt
    except subprocess.TimeoutExpired as exc:
        raw_out = exc.stdout if isinstance(exc.stdout, (bytes, bytearray)) else b""
        partial = raw_out.decode("utf-8", errors="replace")
        txt = f"TIMEOUT after {timeout}s\n{partial}"
        log.write_text(f"$ {cmd_display}\nexit=124 (timeout={timeout}s)\n\n{txt}", encoding="utf-8")
        return 124, txt
    except OSError as exc:
        txt = f"EXEC_ERROR: {exc}"
        log.write_text(f"$ {cmd_display}\nexit=127\n\n{txt}\n", encoding="utf-8")
        return 127, txt


def collect_sources() -> list[Path]:
    foundation_dir = ROOT / "engine/foundation"
    rhi_dir = ROOT / "engine/rendering/rhi"
    main_test = HERE / "test_swapchain_retirement.cpp"
    if not main_test.is_file() or main_test.is_symlink():
        return []
    sources: list[Path] = [main_test]
    # Foundation core sources (excluding tests/)
    if foundation_dir.is_dir():
        for p in sorted(foundation_dir.rglob("*.cpp")):
            if not p.is_file() or p.is_symlink():
                continue
            if "tests" in p.relative_to(ROOT).parts:
                continue
            sources.append(p)
    # RHI core + Null backend sources (excluding other platform backends and tests/)
    for sub in ("binding", "commands", "device", "resources", "sync", "backends/null"):
        sub_dir = rhi_dir / sub
        if sub_dir.is_dir():
            for p in sorted(sub_dir.rglob("*.cpp")):
                if not p.is_file() or p.is_symlink():
                    continue
                if "tests" in p.relative_to(ROOT).parts:
                    continue
                sources.append(p)
    return sources


def scan_owned_cpp_zero_stl() -> list[str]:
    violations: list[str] = []
    for p in OWNED_CPP:
        if p.is_symlink():
            violations.append(f"SYMLINK:{p}")
            continue
        resolved = p.resolve(strict=False)
        if not resolved.is_relative_to(ROOT):
            violations.append(f"OUTSIDE_ROOT:{p}")
            continue
        if not p.is_file():
            violations.append(f"MISSING:{p.relative_to(ROOT).as_posix()}")
            continue
        try:
            text = p.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as exc:
            violations.append(f"READ_ERROR:{p.relative_to(ROOT).as_posix()}:{exc}")
            continue
        stripped = strip_cpp_comments(text)
        rel = p.relative_to(ROOT).as_posix()
        if BANNED_STL_INCLUDE.search(stripped):
            violations.append(f"STL_INCLUDE:{rel}")
        if BANNED_STL_SYMBOL.search(stripped):
            violations.append(f"STL_SYMBOL:{rel}")
    return violations


def write_summary_json_strict(path: Path, summary: dict) -> None:
    if summary.get("scope") != EXPECTED_SCOPE:
        raise ValueError("summary scope mismatch")
    checks_list = summary.get("details")
    if not isinstance(checks_list, list):
        raise ValueError("summary details must be a list")
    if summary.get("checks") != len(checks_list):
        raise ValueError("summary check count mismatch")
    if summary.get("passed", -1) + summary.get("failed", -1) != len(checks_list):
        raise ValueError("summary passed+failed mismatch")

    payload = json.dumps(summary, indent=2, allow_nan=False, ensure_ascii=True) + "\n"
    tmp_path = path.with_name(path.name + ".tmp")
    tmp_path.write_text(payload, encoding="utf-8")
    os.replace(tmp_path, path)

    def reject_constant(token: str) -> None:
        raise ValueError(f"invalid JSON constant: {token}")

    parsed = json.loads(path.read_text(encoding="utf-8"), parse_constant=reject_constant)
    if not isinstance(parsed, dict) or parsed.get("checks") != len(checks_list):
        raise ValueError("summary JSON round-trip validation failed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--clean", action="store_true", help="Remove existing output dir if non-empty")
    parser.add_argument(
        "--timeout",
        type=validate_timeout,
        default=240,
        help="Per-subprocess timeout in seconds (1..3600, default 240)",
    )
    args = parser.parse_args()

    try:
        out = validate_output_dir(args.output, args.clean)
    except ValueError as exc:
        parser.error(str(exc))

    logs = out / "logs"
    obj_dir = out / "obj"
    try:
        logs.mkdir(parents=True, exist_ok=True)
        obj_dir.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        print(f"FAIL cannot create output directories under {out}: {exc}", flush=True)
        return 1

    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    checks: list[dict] = []

    def rec(ok: bool, msg: str) -> None:
        checks.append({"ok": bool(ok), "message": str(msg)})
        print(("PASS " if ok else "FAIL ") + str(msg), flush=True)

    # 1. Strict ADR-0012 zero-STL scan on all owned C++ files.
    stl_hits = scan_owned_cpp_zero_stl()
    rec(not stl_hits, f"ADR-0012 zero-STL scan files={len(OWNED_CPP)} violations={stl_hits}")

    # 2. Standalone header-style syntax check on policy-only vulkan_swapchain.inc (zero Vulkan/OS leak).
    probe_cpp = out / "probe_policy_only.cpp"
    probe_cpp.write_text(
        '#include <stdint.h>\nnamespace nova::rhi {\n'
        '#define NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY 1\n'
        '#include "vulkan_swapchain.inc"\n'
        '#undef NOVA_VULKAN_SWAPCHAIN_POLICY_ONLY\n}\nint main() { return 0; }\n',
        encoding="utf-8",
    )

    cl = shutil.which("cl")
    gpp = shutil.which("g++")
    includes = [
        str(ROOT / "engine/foundation"),
        str(ROOT / "engine/rendering/rhi"),
        str(ROOT / "engine/rendering/rhi/backends/vulkan"),
        str(HERE),
    ]
    exe = out / "nova_swapchain_retirement_tests.exe"
    sources = collect_sources()
    build_timeout = min(3600, max(args.timeout, 300))

    if not sources:
        rec(False, "collect_sources failed: missing test_swapchain_retirement.cpp")
    elif cl:
        inc_flags = [f"/I{d}" for d in includes]
        rc_p, txt_p = run(
            [
                cl, "/nologo", "/std:c++20", "/W4", "/WX", "/utf-8", "/GR-", "/EHs-c-",
                "/showIncludes", "/Zs", *inc_flags, str(probe_cpp),
            ],
            env,
            logs / "policy_probe.log",
            timeout=args.timeout,
            cwd=out,
        )
        leaked = bool(FORBIDDEN_HEADER_LEAK.search(txt_p))
        rec(
            rc_p == 0 and not leaked,
            f"policy-only vulkan_swapchain.inc standalone MSVC check exit={rc_p} leaked={leaked}",
        )

        cmd = [
            cl, "/nologo", "/std:c++20", "/O2", "/W4", "/WX", "/utf-8", "/GR-", "/EHs-c-", "/MT",
            f"/Fo{obj_dir}\\", f"/Fe{exe}",
            *inc_flags,
            *[str(s) for s in sources],
        ]
        rc_b, _ = run(cmd, env, logs / "build_msvc.log", timeout=build_timeout, cwd=out)
        rec(rc_b == 0 and exe.is_file(), f"MSVC build test_swapchain_retirement ({len(sources)} TUs) exit={rc_b}")
    elif gpp:
        inc_flags = [f"-I{d}" for d in includes]
        rc_p, txt_p = run(
            [
                gpp, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                "-H", "-fsyntax-only", *inc_flags, str(probe_cpp),
            ],
            env,
            logs / "policy_probe.log",
            timeout=args.timeout,
            cwd=out,
        )
        leaked = bool(FORBIDDEN_HEADER_LEAK.search(txt_p))
        rec(
            rc_p == 0 and not leaked,
            f"policy-only vulkan_swapchain.inc standalone g++ check exit={rc_p} leaked={leaked}",
        )

        cmd = [
            gpp, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            *inc_flags, *[str(s) for s in sources], "-o", str(exe),
        ]
        rc_b, _ = run(cmd, env, logs / "build_gpp.log", timeout=build_timeout, cwd=out)
        rec(rc_b == 0 and exe.is_file(), f"g++ build test_swapchain_retirement ({len(sources)} TUs) exit={rc_b}")
    else:
        rec(False, "No C++ compiler found (run from MSVC x64 Native Tools environment)")

    bench_line = ""
    test_line = ""
    td021_line = ""
    if exe.is_file():
        rc_r, run_out = run(
            [str(exe)],
            env,
            logs / "run.log",
            timeout=min(args.timeout, 120),
            cwd=out,
        )
        tests_match = None
        bench_match = None
        td021_match = None
        for line in run_out.splitlines():
            if line.startswith("SWAPCHAIN_RETIREMENT_TESTS"):
                print("  " + line, flush=True)
                test_line = line
                tests_match = TESTS_LINE_RE.match(line)
            elif line.startswith("SWAPCHAIN_RETIREMENT_BENCH"):
                print("  " + line, flush=True)
                bench_line = line
                bench_match = BENCH_LINE_RE.match(line)
            elif line.startswith("TD021_BUFFER_SYNC"):
                print("  " + line, flush=True)
                td021_line = line
                td021_match = TD021_LINE_RE.match(line)

        ok_tests = (
            tests_match is not None
            and int(tests_match.group(1)) > 0
            and int(tests_match.group(2)) == 0
            and int(tests_match.group(3)) == 0
            and tests_match.group(4) == EXPECTED_SCOPE
        )
        ok_bench = bench_match is not None and bench_match.group(1) == EXPECTED_SCOPE
        ok_td021 = (
            td021_match is not None
            and int(td021_match.group(1)) > 0
            and int(td021_match.group(3)) == 0
            and int(td021_match.group(4)) == 0
        )
        ok_run = rc_r == 0 and ok_tests and ok_bench and ok_td021
        rec(
            ok_run,
            f"run test_swapchain_retirement exit={rc_r} tests_ok={ok_tests} bench_ok={ok_bench} td021_ok={ok_td021}",
        )
    else:
        rec(False, "test_swapchain_retirement executable missing")

    # 3. Verify zero __pycache__ / .pyc pollution in tests/vulkan_android.
    pycache_hits = [
        str(p.relative_to(ROOT).as_posix())
        for p in sorted(HERE.rglob("*"))
        if p.name == "__pycache__" or p.suffix.lower() == ".pyc"
    ]
    rec(not pycache_hits, f"zero __pycache__/.pyc check violations={pycache_hits}")

    summary = {
        "scope": EXPECTED_SCOPE,
        "checks": len(checks),
        "passed": sum(1 for c in checks if c["ok"]),
        "failed": sum(1 for c in checks if not c["ok"]),
        "test_line": test_line,
        "bench_line": bench_line,
        "td021_line": td021_line,
        "details": checks,
    }
    try:
        write_summary_json_strict(out / "summary.json", summary)
    except (OSError, ValueError) as exc:
        print(f"FAIL writing/validating summary.json: {exc}", flush=True)
        return 1

    print(f"RESULT {'PASS' if summary['failed'] == 0 else 'FAIL'} {summary['passed']}/{summary['checks']}", flush=True)
    return 0 if summary["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
