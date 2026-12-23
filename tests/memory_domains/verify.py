"""Emscripten WASM verification for M1 memory domains, arenas, deferred fences, and OOM strong guarantees (ADR-0021).

Builds and executes `tests/memory_domains/` on:
  1. Emscripten wasm32 Release (em++ 3.1.41, C++20, -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
  2. Emscripten wasm32 ASan+UBSan+LSan (em++ 3.1.41, C++20, -fsanitize=address,undefined + explicit LSan check)

Temporary build artifacts and logs are written strictly out-of-tree (default:
`C:/AA/.temp/NovaEngine/memory_domains`).
"""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/memory_domains")

OWN_SOURCES = (
    "test_main.cpp",
    "test_capacity_boundaries.cpp",
    "test_ledger_order.cpp",
    "test_tracked_session.cpp",
    "test_domains.cpp",
    "test_arena_lease.cpp",
    "test_deferred_fence.cpp",
    "test_oom_containers.cpp",
)
AUDIT_FILES = (
    HERE / "test_harness.hpp",
    HERE / "test_memory_threads.cpp",
    HERE / "test_memory_cost.cpp",
    *(HERE / name for name in OWN_SOURCES),
    *(path for directory in ("accounting", "memory")
      for path in sorted((ROOT / "engine" / "foundation" / directory).glob("*.hpp"))),
)

ENGINE_SOURCES = (
    "engine/foundation/nova_foundation.cpp",
    "engine/scene/world/entity.cpp",
    "engine/rendering/rhi/resources/deferred_deletion.cpp",
    "engine/diagnostics/memory_pressure.cpp",
)

INCLUDE_DIRS = (
    "engine/foundation",
    "engine/scene",
    "engine/rendering/rhi",
    "engine/diagnostics",
    "tests/memory_domains",
)

COMMON_WARN_FLAGS = ("-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti")
WASM_RELEASE_FLAGS = ("-O2", *COMMON_WARN_FLAGS)
WASM_RELEASE_LINK_FLAGS = (
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sSTACK_OVERFLOW_CHECK=2",
)
WASM_SAN_FLAGS = (
    "-O1",
    "-g",
    *COMMON_WARN_FLAGS,
    "-fsanitize=address,undefined",
    "-fno-omit-frame-pointer",
)
WASM_LINK_FLAGS = (
    "-fsanitize=address,undefined",
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sINITIAL_MEMORY=67108864",
    "-sSTACK_OVERFLOW_CHECK=2",
)

STL_FORBIDDEN_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+|conditional_t|numeric_limits|launder)\b)|"
    r"#include\s*<(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|"
    r"algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|deque|list|queue|stack|thread|mutex|condition_variable)>"
)

FORBIDDEN_LINK_RE = re.compile(
    r"user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier",
    re.I,
)

SUMMARY_RE = re.compile(
    r"^SUMMARY cases=(\d+) failed_cases=(\d+) checks=(\d+) failures=(\d+) "
    r"leaks=(\d+) ptr_bits=(\d+) digest=([0-9a-f]{16}) sanitizer=(\S+)$",
    re.M,
)


def require(cond: bool, message: str) -> None:
    if not cond:
        raise RuntimeError(message)


def scan_stl(text: str, label: str) -> None:
    match = STL_FORBIDDEN_RE.search(text)
    if match:
        raise RuntimeError(f"forbidden STL usage in {label}: {match.group(0)!r}")


def run_cmd(out: Path, log_name: str, args: list[str], env: dict[str, str], check: bool = True, timeout: int = 240):
    cmd = list(args)
    cmd[0] = shutil.which(cmd[0]) or cmd[0]
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    # Building an isolated sysroot (including pthread libraries) can take
    # longer than executing the suite. Preserve the original runtime timeout.
    if log_name.endswith("_build"):
        timeout = 3600
    proc = subprocess.run(
        cmd,
        cwd=out,
        env=env,
        timeout=timeout,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    (out / f"{log_name}.log").write_bytes(proc.stdout)
    text = proc.stdout.decode("utf-8", errors="replace").replace("\r\n", "\n")
    if check and proc.returncode != 0:
        print(text[-4000:], flush=True)
        raise RuntimeError(f"command {log_name} failed with exit {proc.returncode}")
    return proc.returncode, text


def verify_stl_and_selftest() -> None:
    # Negative self-test: prove the scanner rejects forbidden STL headers and types
    for bad in ("#include <vector>\n", "std::string name;\n", "std::unordered_map<int, int> m;\n"):
        rejected = False
        try:
            scan_stl(bad, "synthetic-negative")
        except RuntimeError:
            rejected = True
        require(rejected, f"STL scanner failed negative self-test for {bad!r}")

    for path in AUDIT_FILES:
        require(path.is_file(), f"missing source file {path}")
        scan_stl(path.read_text(encoding="utf-8"), str(path.relative_to(ROOT)))


def parse_output(text: str, label: str) -> tuple[list[str], dict[str, str]]:
    case_lines = [line for line in text.splitlines() if line.startswith(("PASS ", "FAIL "))]
    require(len(case_lines) == 23, f"{label}: expected 23 test cases, got {len(case_lines)}")
    for line in case_lines:
        require(line.startswith("PASS "), f"{label}: test case failed: {line}")
    m = SUMMARY_RE.search(text)
    require(m is not None, f"{label}: missing SUMMARY line in output:\n{text}")
    summary = {
        "cases": m.group(1),
        "failed_cases": m.group(2),
        "checks": m.group(3),
        "failures": m.group(4),
        "leaks": m.group(5),
        "ptr_bits": m.group(6),
        "digest": m.group(7),
        "sanitizer": m.group(8),
    }
    require(summary["failed_cases"] == "0", f"{label}: failed_cases={summary['failed_cases']}")
    require(summary["failures"] == "0", f"{label}: failures={summary['failures']}")
    require(summary["leaks"] == "0", f"{label}: leaks={summary['leaks']}")
    return case_lines, summary


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify M1 memory domains, arenas, deferred fences, and OOM suites.")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT, help="Out-of-tree build and log directory.")
    args = parser.parse_args()

    out = args.output.resolve()
    repo_root = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    require(
        not out.is_relative_to(repo_root) and not repo_root.is_relative_to(out),
        f"output directory must be outside repository: {out}",
    )
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    # 1. Zero-STL static audit + negative self-test
    verify_stl_and_selftest()
    print(f"STL-CHECK PASS ({len(AUDIT_FILES)} files clean, negative self-test verified)", flush=True)

    # 2. Record tool versions
    _, emxx_ver = run_cmd(out, "emxx_version", ["em++", "--version"], env)
    _, node_ver = run_cmd(out, "node_version", ["node", "--version"], env)
    print(f"TOOLS em++={emxx_ver.splitlines()[0]} | node={node_ver.strip()}", flush=True)

    includes = [f"-I{ROOT / d}" for d in INCLUDE_DIRS]
    sources = [str(ROOT / s) for s in ENGINE_SOURCES] + [str(HERE / s) for s in OWN_SOURCES]

    # 3. Build & run Emscripten wasm32 Release
    rel_dir = out / "wasm_release"
    rel_dir.mkdir(parents=True, exist_ok=True)
    rel_js = rel_dir / "nova_memory_domains_tests.js"
    rel_map = rel_dir / "nova_memory_domains_tests.map"
    run_cmd(
        out,
        "wasm_release_build",
        [
            "em++",
            *WASM_RELEASE_FLAGS,
            *includes,
            *sources,
            *WASM_RELEASE_LINK_FLAGS,
            f"-Wl,-Map={rel_map}",
            "-o",
            str(rel_js),
        ],
        env,
    )

    # Inspect Release link map
    map_text = rel_map.read_text(encoding="utf-8", errors="replace")
    bad_map = FORBIDDEN_LINK_RE.search(wasm_link_names(map_text))
    require(bad_map is None, f"wasm_release link map contains forbidden dependency: {bad_map.group(0) if bad_map else ''}")

    _, rel_out = run_cmd(out, "wasm_release_run", ["node", str(rel_js)], env)
    rel_cases, rel_summary = parse_output(rel_out, "wasm_release")
    require(rel_summary["ptr_bits"] == "32", f"wasm_release expected 32-bit, got {rel_summary['ptr_bits']}")
    print(
        f"WASM-RELEASE PASS cases={rel_summary['cases']} checks={rel_summary['checks']} "
        f"leaks={rel_summary['leaks']} digest={rel_summary['digest']}",
        flush=True,
    )

    # 4. Build & run Emscripten wasm32 with ASan + UBSan + LSan
    wasm_dir = out / "wasm_asan"
    wasm_dir.mkdir(parents=True, exist_ok=True)
    wasm_js = wasm_dir / "nova_memory_domains_tests.js"
    run_cmd(
        out,
        "wasm_asan_build",
        [
            "em++",
            *WASM_SAN_FLAGS,
            *includes,
            *sources,
            *WASM_LINK_FLAGS,
            "-o",
            str(wasm_js),
        ],
        env,
    )

    _, wasm_out = run_cmd(out, "wasm_asan_run", ["node", str(wasm_js)], env)
    require("ERROR:" not in wasm_out and "runtime error:" not in wasm_out, f"sanitizer error in wasm run:\n{wasm_out}")
    wasm_cases, wasm_summary = parse_output(wasm_out, "wasm_asan")
    require(wasm_summary["ptr_bits"] == "32", f"wasm expected 32-bit, got {wasm_summary['ptr_bits']}")
    require(
        wasm_summary["sanitizer"] == "asan+ubsan+lsan",
        f"wasm sanitizer not active: {wasm_summary['sanitizer']}",
    )
    print(
        f"WASM-ASAN-UBSAN PASS cases={wasm_summary['cases']} checks={wasm_summary['checks']} "
        f"leaks={wasm_summary['leaks']} digest={wasm_summary['digest']} sanitizer={wasm_summary['sanitizer']}",
        flush=True,
    )

    # 5. Negative ASan/LSan self-test: prove Emscripten LSan catches a real leak
    probe_dir = out / "lsan_probe"
    probe_dir.mkdir(parents=True, exist_ok=True)
    probe_cpp = probe_dir / "leak_probe.cpp"
    probe_js = probe_dir / "leak_probe.js"
    probe_cpp.write_text(
        "#include <stdlib.h>\n"
        "#include <sanitizer/lsan_interface.h>\n"
        "static void trigger_leak() { void* p = malloc(128); *static_cast<volatile char*>(p) = 1; }\n"
        "int main() { trigger_leak(); __lsan_do_leak_check(); return 0; }\n",
        encoding="utf-8",
    )
    run_cmd(
        out,
        "lsan_probe_build",
        ["em++", *WASM_SAN_FLAGS, str(probe_cpp), *WASM_LINK_FLAGS, "-o", str(probe_js)],
        env,
    )
    rc, probe_out = run_cmd(out, "lsan_probe_run", ["node", str(probe_js)], env, check=False)
    require(
        rc != 0 and "LeakSanitizer: detected memory leaks" in probe_out,
        f"LSan negative self-test failed (rc={rc}):\n{probe_out}",
    )
    print("LSAN-SELFTEST PASS (deliberate 128B leak caught by LeakSanitizer, rc!=0)", flush=True)

    # 6. Cross-configuration parity check (wasm32 Release vs ASan/UBSan/LSan)
    require(rel_cases == wasm_cases, "case-by-case output mismatch between wasm_release and wasm_asan")
    require(rel_summary["cases"] == wasm_summary["cases"], "case count mismatch")
    require(rel_summary["checks"] == wasm_summary["checks"], "check count mismatch")
    require(rel_summary["digest"] == wasm_summary["digest"], "digest mismatch between wasm_release and wasm_asan")

    # Measure the release path outside sanitizers, which interpose malloc.
    cost = out / "memory_cost.js"
    run_cmd(out, "cost_build", [
        "em++", *WASM_RELEASE_FLAGS, *includes, str(HERE / "test_memory_cost.cpp"),
        *WASM_RELEASE_LINK_FLAGS, "-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free", "-o", str(cost),
    ], env)
    _, cost_text = run_cmd(out, "cost_run", ["node", str(cost)], env)
    require("COST PASS" in cost_text and "magic_zeroed=1" in cost_text, "heap allocation / magic zero probe failed")
    print(cost_text.strip(), flush=True)

    # Verify Shipping profile demotes DomainBoundAllocator while exposing TrackedMemorySession via foundation.hpp.
    ship_dir = out / "shipping_probe"
    ship_dir.mkdir(parents=True, exist_ok=True)
    ship_ok = ship_dir / "ship_ok.cpp"
    ship_ok.write_text(
        '#include "accounting/host_owned_allocator.hpp"\n'
        '#include "foundation.hpp"\n'
        'void CheckTracked(nova::MemoryAccounting& a, nova::AllocatorContext c) {\n'
        '    nova::HostOwnedAllocator<4> host(c);\n'
        '    (void)host.Context();\n'
        '    (void)host.Close();\n'
        '    nova::TrackedMemorySession s(a, c);\n'
        '    nova::TrackedMemorySnapshot snap{};\n'
        '    s.CopySnapshot(snap);\n'
        '}\n',
        encoding="utf-8",
    )
    run_cmd(out, "shipping_ok_build", [
        "em++", *COMMON_WARN_FLAGS, "-DNOVA_SHIPPING=1", *includes, "-fsyntax-only", str(ship_ok),
    ], env)
    ship_neg = ship_dir / "ship_neg.cpp"
    ship_neg.write_text(
        '#include "foundation.hpp"\n'
        'void Bad(nova::MemoryAccounting& a) {\n'
        '    nova::DomainBoundAllocator d(a, 0);\n'
        '    (void)d;\n'
        '}\n',
        encoding="utf-8",
    )
    rc_ship, ship_neg_out = run_cmd(out, "shipping_neg_build", [
        "em++", *COMMON_WARN_FLAGS, "-DNOVA_SHIPPING=1", *includes, "-fsyntax-only", str(ship_neg),
    ], env, check=False)
    require(rc_ship != 0 and "DomainBoundAllocator" in ship_neg_out,
            f"NOVA_SHIPPING=1 must reject DomainBoundAllocator:\n{ship_neg_out}")
    print("SHIPPING-DEMOTION PASS (TrackedMemorySession exposed, DomainBoundAllocator rejected under NOVA_SHIPPING=1)", flush=True)

    # A fixed shared heap avoids view replacement in the worker stress test.
    threads = out / "memory_threads.js"
    run_cmd(out, "threads_build", [
        "em++", *WASM_RELEASE_FLAGS, *includes, str(HERE / "test_memory_threads.cpp"),
        "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1",
        "-sINITIAL_MEMORY=67108864", "-sSTACK_OVERFLOW_CHECK=2",
        "-pthread", "-sPTHREAD_POOL_SIZE=2", "-o", str(threads),
    ], env)
    _, threaded = run_cmd(out, "threads_run", ["node", str(threads)], env, timeout=45)
    require("THREADS PASS" in threaded, "concurrent snapshot probe failed")
    print(threaded.strip(), flush=True)

    norm_cases = "\n".join(rel_cases) + "\n"
    cases_sha = hashlib.sha256(norm_cases.encode("utf-8")).hexdigest()
    print(
        f"RESULT PASS wasm32 Release vs ASan/UBSan/LSan parity verified: cases={rel_summary['cases']} "
        f"checks={rel_summary['checks']} failures=0 leaks=0 digest={rel_summary['digest']} "
        f"cases_sha256={cases_sha}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
