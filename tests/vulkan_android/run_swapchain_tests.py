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
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OWNED_CPP = (
    ROOT / "engine/rendering/rhi/backends/vulkan/vulkan_swapchain.inc",
    ROOT / "engine/rendering/rhi/backends/vulkan/vulkan_device.cpp",
    HERE / "test_swapchain_retirement.cpp",
)
BANNED_STL = re.compile(
    r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|queue|stack|"
    r"optional|variant|any|regex|chrono|thread|mutex)>",
    re.I,
)
DEFAULT_OUT = Path("F:/NovaChecks/swarm-70e1620/n01-vk-swapchain-rec/swapchain_tests")


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int = 240) -> tuple[int, str]:
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    txt = p.stdout.decode("utf-8", errors="replace")
    log.write_text(f"$ {' '.join(cmd)}\nexit={p.returncode}\n\n{txt}", encoding="utf-8")
    return p.returncode, txt


def collect_sources() -> list[Path]:
    foundation_dir = ROOT / "engine/foundation"
    rhi_dir = ROOT / "engine/rendering/rhi"
    sources: list[Path] = [HERE / "test_swapchain_retirement.cpp"]
    # Foundation core sources (excluding tests/)
    for p in sorted(foundation_dir.rglob("*.cpp")):
        if "tests" in p.parts:
            continue
        sources.append(p)
    # RHI core + Null backend sources (excluding other platform backends and tests/)
    for sub in ("binding", "commands", "device", "resources", "sync", "backends/null"):
        sub_dir = rhi_dir / sub
        if sub_dir.is_dir():
            for p in sorted(sub_dir.rglob("*.cpp")):
                if "tests" in p.parts:
                    continue
                sources.append(p)
    return sources


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--clean", action="store_true", help="Remove existing output dir if non-empty")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    if out.exists() and any(out.iterdir()):
        if args.clean:
            shutil.rmtree(out)
        else:
            parser.error("--output must be a new or empty directory (or pass --clean)")
    logs = out / "logs"
    obj_dir = out / "obj"
    logs.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    checks: list[dict] = []

    def rec(ok: bool, msg: str) -> None:
        checks.append({"ok": bool(ok), "message": msg})
        print(("PASS " if ok else "FAIL ") + msg, flush=True)

    # 1. Strict ADR-0012 zero-STL scan on all owned C++ files.
    stl_hits = []
    for p in OWNED_CPP:
        if not p.is_file():
            stl_hits.append(f"MISSING:{p}")
        elif BANNED_STL.search(p.read_text(encoding="utf-8")):
            stl_hits.append(str(p.relative_to(ROOT)))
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

    if cl:
        inc_flags = [f"/I{d}" for d in includes]
        rc_p, txt_p = run(
            [cl, "/nologo", "/std:c++20", "/W4", "/WX", "/utf-8", "/GR-", "/EHs-c-", "/showIncludes", "/Zs",
             *inc_flags, str(probe_cpp)],
            env,
            logs / "policy_probe.log",
        )
        leaked = bool(re.search(r"[/\\](vulkan[/\\]vulkan.*\.h|android[/\\]native_window\.h|windows\.h)", txt_p, re.I))
        rec(rc_p == 0 and not leaked, "policy-only vulkan_swapchain.inc standalone MSVC check (zero Vulkan/OS leak)")

        sources = collect_sources()
        cmd = [
            cl, "/nologo", "/std:c++20", "/O2", "/W4", "/WX", "/utf-8", "/GR-", "/EHs-c-", "/MT",
            f"/Fo{obj_dir}\\", f"/Fe{exe}",
            *inc_flags,
            *[str(s) for s in sources],
        ]
        rc_b, _ = run(cmd, env, logs / "build_msvc.log", timeout=300)
        rec(rc_b == 0 and exe.is_file(), f"MSVC build test_swapchain_retirement ({len(sources)} TUs) exit={rc_b}")
    elif gpp:
        inc_flags = [f"-I{d}" for d in includes]
        rc_p, txt_p = run(
            [gpp, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
             "-H", "-fsyntax-only", *inc_flags, str(probe_cpp)],
            env,
            logs / "policy_probe.log",
        )
        leaked = bool(re.search(r"[/\\](vulkan[/\\]vulkan.*\.h|android[/\\]native_window\.h|windows\.h)", txt_p, re.I))
        rec(rc_p == 0 and not leaked, "policy-only vulkan_swapchain.inc standalone g++ check (zero Vulkan/OS leak)")

        sources = collect_sources()
        cmd = [
            gpp, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
            *inc_flags, *[str(s) for s in sources], "-o", str(exe),
        ]
        rc_b, _ = run(cmd, env, logs / "build_gpp.log", timeout=300)
        rec(rc_b == 0 and exe.is_file(), f"g++ build test_swapchain_retirement ({len(sources)} TUs) exit={rc_b}")
    else:
        rec(False, "No C++ compiler found (run from MSVC x64 Native Tools environment)")

    bench_line = ""
    test_line = ""
    if exe.is_file():
        rc_r, run_out = run([str(exe)], env, logs / "run.log", timeout=120)
        ok_run = (
            rc_r == 0
            and "failures=0 leaks=0" in run_out
            and "SWAPCHAIN_RETIREMENT_TESTS " in run_out
            and "SWAPCHAIN_RETIREMENT_BENCH " in run_out
            and "TD021_BUFFER_SYNC " in run_out
        )
        rec(ok_run, f"run test_swapchain_retirement exit={rc_r}")
        for line in run_out.splitlines():
            if line.startswith(("SWAPCHAIN_RETIREMENT_TESTS", "SWAPCHAIN_RETIREMENT_BENCH", "TD021_BUFFER_SYNC")):
                print("  " + line, flush=True)
                if line.startswith("SWAPCHAIN_RETIREMENT_BENCH"):
                    bench_line = line
                elif line.startswith("SWAPCHAIN_RETIREMENT_TESTS"):
                    test_line = line
    else:
        rec(False, "test_swapchain_retirement executable missing")

    summary = {
        "scope": "host_offline_contract_not_physical_vk12_13_device",
        "checks": len(checks),
        "passed": sum(1 for c in checks if c["ok"]),
        "failed": sum(1 for c in checks if not c["ok"]),
        "test_line": test_line,
        "bench_line": bench_line,
        "details": checks,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"RESULT {'PASS' if summary['failed'] == 0 else 'FAIL'} {summary['passed']}/{summary['checks']}", flush=True)
    return 0 if summary["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
