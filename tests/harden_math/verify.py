#!/usr/bin/env python3
"""Emscripten WASM verification for Foundation Math hardening suite (tests/harden_math/).

Builds and executes `tests/harden_math/` on:
  1. Emscripten wasm32 Release (em++, C++20, -O2 -ffp-contract=off -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
  2. Emscripten wasm32 Sanitizer (em++, C++20, -O1 -g -ffp-contract=off -fsanitize=address,undefined + LSan)

Verifies:
  - ADR-0012 zero-STL static audit (with negative self-test)
  - Zero Foundation heap leaks (HeapAllocator + Emscripten LSan + LSan negative self-test)
  - WASM link map purity and WASM import purity (env/WASI only)
  - Exact WASM Release vs WASM ASan/UBSan/LSan bitwise parity

Temporary build artifacts and logs stay strictly out-of-tree under --output
(default: C:/AA/.temp/NovaEngine/unit-harden-1).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_harden_math"

MATH_HEADERS = (
    "math/vec2.hpp",
    "math/rect2.hpp",
    "math/transform2d.hpp",
    "math/integer_math.hpp",
    "math/pcg32.hpp",
    "math/color.hpp",
    "math/mat4.hpp",
)

OWN_HEADERS = ("test_harness.hpp",)
OWN_SOURCES = (
    "test_main.cpp",
    "test_vec_rect_2d.cpp",
    "test_affine_parity.cpp",
)

ENGINE_SOURCES = ("engine/foundation/nova_foundation.cpp",)
INCLUDE_DIRS = ("engine/foundation", "tests/harden_math")

COMMON_FLAGS = (
    "-std=c++20",
    "-ffp-contract=off",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-exceptions",
    "-fno-rtti",
)
WASM_REL_FLAGS = ("-O2", *COMMON_FLAGS)
WASM_REL_LINK_FLAGS = (
    "-O2",
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sSTACK_OVERFLOW_CHECK=2",
)
WASM_SAN_FLAGS = (
    "-O1",
    "-g",
    *COMMON_FLAGS,
    "-fsanitize=address,undefined",
    "-fno-omit-frame-pointer",
)
WASM_SAN_LINK_FLAGS = (
    "-fsanitize=address,undefined",
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sINITIAL_MEMORY=67108864",
    "-sSTACK_OVERFLOW_CHECK=2",
)

STL_FORBIDDEN_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+|numeric_limits|launder)\b)|"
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
    r"leaks=(\d+) ptr_bits=(\d+) bitwise_digest=([0-9a-f]{16}) "
    r"transcendental_digest=([0-9a-f]{16}) sanitizer=(\S+)$",
    re.M,
)

WASM_IMPORTS_JS = (
    "const fs=require('fs');"
    "const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
    "console.log(JSON.stringify(WebAssembly.Module.imports(mod)));"
)


def require(cond: bool, message: str) -> None:
    if not cond:
        raise RuntimeError(message)


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    override = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    candidates: list[Path] = []
    if override:
        tc_root = Path(override)
        candidates.extend([
            tc_root / "emsdk" / "install" / "emscripten",
            tc_root / "emsdk" / "install" / "bin",
            tc_root / "emsdk" / "upstream" / "emscripten",
            tc_root / "emsdk" / "upstream" / "bin",
            tc_root / "tools" / "emscripten",
            tc_root / "tools" / "bin",
            tc_root,
        ])
        em_cfg = tc_root / "emsdk" / ".emscripten"
        if em_cfg.is_file() and not env.get("EM_CONFIG"):
            env["EM_CONFIG"] = str(em_cfg)
    base_path = env.get("PATH", "")
    parts = [str(p) for p in candidates if p.is_dir()]
    if parts:
        env["PATH"] = os.pathsep.join(parts + ([base_path] if base_path else []))
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def build_sanitizer_env(base_env: dict[str, str], out: Path) -> dict[str, str]:
    env = dict(base_env)
    em_cache_str = env.get("EM_CACHE", "")
    if em_cache_str:
        lib_dir = Path(em_cache_str) / "sysroot" / "lib" / "wasm32-emscripten"
        if all((lib_dir / lib).is_file() for lib in ("libasan_rt.a", "libubsan_rt.a", "liblsan_common_rt.a", "libc-asan.a")):
            return env
    frozen = env.pop("EM_FROZEN_CACHE", None)
    em_cfg_path = env.get("EM_CONFIG", "")
    needs_writable = bool(frozen)
    if em_cfg_path and Path(em_cfg_path).is_file():
        cfg_text = Path(em_cfg_path).read_text(encoding="utf-8", errors="replace")
        if "FROZEN_CACHE" in cfg_text:
            needs_writable = True
    if not needs_writable:
        return env
    san_cache = out / "em_cache_san"
    san_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(san_cache)
    if em_cfg_path and Path(em_cfg_path).is_file():
        lines = []
        for ln in Path(em_cfg_path).read_text(encoding="utf-8", errors="replace").splitlines():
            stripped = ln.strip()
            if stripped.startswith("FROZEN_CACHE") or stripped.startswith("CACHE"):
                continue
            lines.append(ln)
        lines.append(f"CACHE = r'{san_cache}'")
        san_cfg = out / "emconfig_san.py"
        san_cfg.write_text("\n".join(lines) + "\n", encoding="ascii")
        env["EM_CONFIG"] = str(san_cfg)
    return env


def run_cmd(
    out: Path,
    log_name: str,
    args: list[str],
    env: dict[str, str],
    check: bool = True,
    timeout: int = 240,
) -> tuple[int, str]:
    cmd = list(args)
    resolved = shutil.which(cmd[0], path=env.get("PATH"))
    if resolved:
        cmd[0] = resolved
    if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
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


def scan_stl(text: str, label: str) -> None:
    match = STL_FORBIDDEN_RE.search(text)
    if match:
        raise RuntimeError(f"forbidden STL usage in {label}: {match.group(0)!r}")


def verify_stl_and_selftest() -> None:
    for bad in ("#include <vector>\n", "std::string s;\n", "std::min(1, 2);\n"):
        rejected = False
        try:
            scan_stl(bad, "synthetic-negative")
        except RuntimeError:
            rejected = True
        require(rejected, f"STL scanner failed negative self-test for {bad!r}")

    sys.path.insert(0, str(ROOT / "scripts"))
    import check_docs  # type: ignore

    for name in (*OWN_HEADERS, *OWN_SOURCES):
        path = HERE / name
        require(path.is_file(), f"missing source file {path}")
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8")
        scan_stl(text, rel)
        violations = list(check_docs.cpp_violations(rel, text))
        require(not violations, f"check_docs.cpp_violations reported: {violations}")
    for hdr in MATH_HEADERS:
        path = ROOT / "engine" / "foundation" / hdr
        require(path.is_file(), f"missing math header {path}")
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8")
        scan_stl(text, rel)
        violations = list(check_docs.cpp_violations(rel, text))
        require(not violations, f"check_docs.cpp_violations reported: {violations}")


def verify_standalone_math_headers(out: Path, env: dict[str, str]) -> list[str]:
    hdr_dir = out / "header_standalone"
    hdr_dir.mkdir(parents=True, exist_ok=True)
    foundation_inc = ROOT / "engine" / "foundation"
    checked: list[str] = []
    for rel in MATH_HEADERS:
        stem = Path(rel).stem
        tu = hdr_dir / f"standalone_{stem}.cpp"
        tu.write_text(f'#include "{rel}"\nint nova_math_hdr_probe_{stem}() noexcept {{ return 0; }}\n', encoding="utf-8")
        run_cmd(
            out,
            f"standalone_{stem}",
            ["em++", *WASM_REL_FLAGS, f"-I{foundation_inc}", "-fsyntax-only", str(tu)],
            env,
        )
        checked.append(rel)
    print(f"HEADERS-CHECK PASS ({len(checked)} math headers standalone OK)", flush=True)
    return checked


def parse_output(text: str, label: str) -> tuple[list[str], dict[str, str]]:
    case_lines = [line.strip() for line in text.splitlines() if line.startswith(("PASS ", "FAIL "))]
    expected_ids = ["MATH-H00", "MATH-H01", "MATH-H02", "MATH-H03", "MATH-H04", "MATH-H12"]
    require([line.split()[1] for line in case_lines] == expected_ids, f"{label}: unexpected cases {case_lines}")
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
        "bitwise_digest": m.group(7),
        "transcendental_digest": m.group(8),
        "sanitizer": m.group(9),
    }
    require(int(summary["cases"]) == len(case_lines), f"{label}: case count mismatch")
    require(summary["failed_cases"] == "0", f"{label}: failed_cases={summary['failed_cases']}")
    require(summary["failures"] == "0", f"{label}: failures={summary['failures']}")
    require(summary["leaks"] == "0", f"{label}: leaks={summary['leaks']}")
    return case_lines, summary


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify Foundation Math hardening suite on Emscripten WASM.")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT, help="Out-of-tree build and log directory.")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"output directory must be outside repository: {out}")
    out.mkdir(parents=True, exist_ok=True)
    for sub in ("header_standalone", "wasm_release", "wasm_asan", "lsan_probe"):
        sub_path = out / sub
        if sub_path.exists():
            shutil.rmtree(sub_path)
    env = build_env(out)
    san_env = build_sanitizer_env(env, out)

    require(
        shutil.which("em++", path=env.get("PATH")) is not None,
        "em++ not found on PATH (set PATH / NOVA_TOOLCHAIN_ROOT / EM_CONFIG to Emscripten toolchain)",
    )
    require(shutil.which("node", path=env.get("PATH")) is not None, "node not found on PATH")

    # 1. Zero-STL static audit + negative self-test
    verify_stl_and_selftest()
    print(
        f"STL-CHECK PASS ({len(OWN_HEADERS) + len(OWN_SOURCES) + len(MATH_HEADERS)} files clean, negative self-test verified)",
        flush=True,
    )

    # 2. Record tool versions & verify standalone math headers
    _, emxx_ver = run_cmd(out, "emxx_version", ["em++", "--version"], env)
    _, node_ver = run_cmd(out, "node_version", ["node", "--version"], env)
    emxx_line = emxx_ver.splitlines()[0]
    node_line = node_ver.strip()
    print(f"TOOLS em++={emxx_line} | node={node_line}", flush=True)
    checked_headers = verify_standalone_math_headers(out, env)

    includes = [f"-I{ROOT / d}" for d in INCLUDE_DIRS]
    sources = [str(ROOT / s) for s in ENGINE_SOURCES] + [str(HERE / s) for s in OWN_SOURCES]

    # 3. Build & run Emscripten wasm32 Release (-O2 -ffp-contract=off)
    wasm_rel_dir = out / "wasm_release"
    wasm_rel_dir.mkdir(parents=True, exist_ok=True)
    wasm_rel_js = wasm_rel_dir / "nova_harden_math.js"
    wasm_rel_map = wasm_rel_dir / "nova_harden_math.map"
    run_cmd(
        out,
        "wasm_release_build",
        [
            "em++",
            *WASM_REL_FLAGS,
            *includes,
            *sources,
            *WASM_REL_LINK_FLAGS,
            f"-Wl,-Map={wasm_rel_map}",
            "-o",
            str(wasm_rel_js),
        ],
        env,
    )
    map_text = wasm_rel_map.read_text(encoding="utf-8", errors="replace")
    bad_map = FORBIDDEN_LINK_RE.search(wasm_link_names(map_text))
    require(bad_map is None, f"wasm_release link map contains forbidden dependency: {bad_map.group(0) if bad_map else ''}")

    _, wasm_imp_out = run_cmd(
        out,
        "wasm_release_imports",
        ["node", "-e", WASM_IMPORTS_JS, str(wasm_rel_js.with_suffix(".wasm"))],
        env,
    )
    wasm_imports = json.loads(wasm_imp_out.strip())
    bad_wasm_imp = [item for item in wasm_imports if item.get("module") not in ("env", "wasi_snapshot_preview1")]
    require(not bad_wasm_imp, f"unexpected WASM imports: {bad_wasm_imp}")

    _, wasm_rel_out = run_cmd(out, "wasm_release_run", ["node", str(wasm_rel_js)], env)
    wasm_rel_cases, wasm_rel_summary = parse_output(wasm_rel_out, "wasm_release")
    require(wasm_rel_summary["ptr_bits"] == "32", f"wasm expected 32-bit, got {wasm_rel_summary['ptr_bits']}")
    print(
        f"WASM-RELEASE PASS cases={wasm_rel_summary['cases']} checks={wasm_rel_summary['checks']} "
        f"leaks={wasm_rel_summary['leaks']} bitwise={wasm_rel_summary['bitwise_digest']} "
        f"transcendental={wasm_rel_summary['transcendental_digest']}",
        flush=True,
    )

    # 4. Build & run Emscripten wasm32 ASan + UBSan + LSan
    wasm_san_dir = out / "wasm_asan"
    wasm_san_dir.mkdir(parents=True, exist_ok=True)
    wasm_san_js = wasm_san_dir / "nova_harden_math_asan.js"
    run_cmd(
        out,
        "wasm_asan_build",
        [
            "em++",
            *WASM_SAN_FLAGS,
            *includes,
            *sources,
            *WASM_SAN_LINK_FLAGS,
            "-o",
            str(wasm_san_js),
        ],
        san_env,
    )
    _, wasm_san_out = run_cmd(out, "wasm_asan_run", ["node", str(wasm_san_js)], san_env)
    require("ERROR:" not in wasm_san_out and "runtime error:" not in wasm_san_out, f"sanitizer error:\n{wasm_san_out}")
    wasm_san_cases, wasm_san_summary = parse_output(wasm_san_out, "wasm_asan")
    require(wasm_san_summary["ptr_bits"] == "32", f"wasm_asan expected 32-bit, got {wasm_san_summary['ptr_bits']}")
    require(
        wasm_san_summary["sanitizer"] == "asan+ubsan+lsan",
        f"wasm sanitizer not active: {wasm_san_summary['sanitizer']}",
    )
    print(
        f"WASM-ASAN-UBSAN PASS cases={wasm_san_summary['cases']} checks={wasm_san_summary['checks']} "
        f"leaks={wasm_san_summary['leaks']} bitwise={wasm_san_summary['bitwise_digest']} "
        f"transcendental={wasm_san_summary['transcendental_digest']} sanitizer={wasm_san_summary['sanitizer']}",
        flush=True,
    )

    # 5. Negative LSan self-test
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
        ["em++", *WASM_SAN_FLAGS, str(probe_cpp), *WASM_SAN_LINK_FLAGS, "-o", str(probe_js)],
        san_env,
    )
    rc, probe_out = run_cmd(out, "lsan_probe_run", ["node", str(probe_js)], san_env, check=False)
    require(
        rc != 0 and "LeakSanitizer: detected memory leaks" in probe_out,
        f"LSan negative self-test failed (rc={rc}):\n{probe_out}",
    )
    print("LSAN-SELFTEST PASS (deliberate 128B leak caught by LeakSanitizer, rc!=0)", flush=True)

    # 6. Strict cross-profile bitwise parity check (WASM -O2 == WASM ASan/UBSan/LSan)
    require(wasm_rel_cases == wasm_san_cases, "case-by-case bitwise output mismatch between wasm_release and wasm_asan")
    require(wasm_rel_summary["cases"] == wasm_san_summary["cases"], "case count mismatch")
    require(wasm_rel_summary["checks"] == wasm_san_summary["checks"], "check count mismatch")
    require(
        wasm_rel_summary["bitwise_digest"] == wasm_san_summary["bitwise_digest"],
        f"bitwise_digest mismatch: wasm_rel={wasm_rel_summary['bitwise_digest']} "
        f"wasm_san={wasm_san_summary['bitwise_digest']}",
    )
    transcendental_exact = wasm_rel_summary["transcendental_digest"] == wasm_san_summary["transcendental_digest"]
    require(transcendental_exact, "wasm_release and wasm_asan transcendental_digest mismatch")

    norm_cases = "\n".join(wasm_rel_cases) + "\n"
    cases_sha = hashlib.sha256(norm_cases.encode("utf-8")).hexdigest()
    summary_payload = {
        "result": "PASS",
        "suite": "tests/harden_math",
        "passed": int(wasm_rel_summary["cases"]),
        "failed": 0,
        "failures": 0,
        "checked_headers": checked_headers,
        "tools": {"em++": emxx_line, "node": node_line},
        "wasm_release": wasm_rel_summary,
        "wasm_asan": wasm_san_summary,
        "wasm_import_modules": sorted({item.get("module", "") for item in wasm_imports}),
        "bitwise_parity_exact": True,
        "transcendental_parity_exact": transcendental_exact,
        "cases_sha256": cases_sha,
        "cases": wasm_rel_cases,
    }
    summary_text = json.dumps(summary_payload, indent=2) + "\n"
    (out / "verification_summary.json").write_text(summary_text, encoding="utf-8", newline="\n")
    (out / "summary.json").write_text(summary_text, encoding="utf-8", newline="\n")
    print(
        f"RESULT PASS WASM Release vs ASan/UBSan/LSan bitwise parity verified: cases={wasm_rel_summary['cases']} "
        f"checks={wasm_rel_summary['checks']} failures=0 leaks=0 "
        f"bitwise_digest={wasm_rel_summary['bitwise_digest']} "
        f"transcendental_exact={transcendental_exact} "
        f"cases_sha256={cases_sha}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
