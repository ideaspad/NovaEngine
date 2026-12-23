"""Standalone multi-world & 50K scene stress verification driver.

Builds and runs tests/scene_stress across 3 Emscripten WASM targets in an out-of-tree temp dir:
  1. wasm32_release (Emscripten em++, Release -O2 -ffp-contract=off)
  2. wasm32_asan    (Emscripten em++, -O1 -g -fsanitize=address)
  3. wasm32_ubsan   (Emscripten em++, -O1 -g -fsanitize=undefined)

Verifies zero-STL compliance, standalone header compilation, Wasm import
hygiene, Emscripten ASan/UBSan live fault trapping, zero memory leaks, and
byte-for-byte 1,000-tick canonical world fingerprint parity across all targets.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]

sys.path.insert(0, str(REPO_ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/scene_stress/run")

ALLOWED_SYSTEM_HEADERS = {
    "stddef.h",
    "stdint.h",
    "stdlib.h",
    "string.h",
    "stdio.h",
    "math.h",
    "time.h",
    "assert.h",
    "limits",
    "type_traits",
    "utility",
    "initializer_list",
    "atomic",
    "new",
}

FORBIDDEN_STL_HEADERS = set(
    """
    algorithm any array bitset chrono deque execution expected filesystem flat_map flat_set
    format forward_list fstream functional generator hive inplace_vector iomanip ios iosfwd
    iostream istream iterator list map mdspan memory memory_resource numeric optional ostream
    print queue random ranges ratio regex scoped_allocator set span spanstream sstream stack
    stacktrace string string_view strstream syncstream thread tuple typeindex unordered_map
    unordered_set valarray variant vector
    """.split()
)

FORBIDDEN_STD_TOKENS = re.compile(
    r"\bstd::(?:vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|queue|"
    r"stack|array|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple|span|"
    r"sort|stable_sort|find|find_if|copy|fill|transform|accumulate|chrono|cout|cerr|cin|"
    r"stringstream|ostringstream|istringstream|ifstream|ofstream|fstream|filesystem|regex|"
    r"mt19937|random_device)\b"
)

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)

FORBIDDEN_IMPORTS = re.compile(
    r"user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl\b|nova_(?:kernel|jobs|physics|render|script|ui)|godot|webgpu|metal\.framework",
    re.I,
)

WASM_IMPORTS_JS = (
    "const fs=require('fs');"
    "const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
    "console.log(JSON.stringify(WebAssembly.Module.imports(mod)));"
)

ENGINE_READONLY_DIRS = (
    "engine/scene",
    "engine/foundation",
)


def strip_comments_and_strings(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "/":
                state = "line_comment"
                out.append("  ")
                i += 2
                continue
            if ch == "/" and nxt == "*":
                state = "block_comment"
                out.append("  ")
                i += 2
                continue
            if ch == '"':
                state = "string"
                out.append(" ")
                i += 1
                continue
            if ch == "'":
                state = "char"
                out.append(" ")
                i += 1
                continue
            out.append(ch)
            i += 1
        elif state == "line_comment":
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
        elif state == "block_comment":
            if ch == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
        else:
            if ch == "\\" and i + 1 < n:
                out.append("  ")
                i += 2
                continue
            if (state == "string" and ch == '"') or (state == "char" and ch == "'"):
                state = "code"
                out.append(" ")
                i += 1
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
    return "".join(out)


def audit_cpp_text(label: str, raw: str) -> list[str]:
    errors = []
    stripped = strip_comments_and_strings(raw)
    for match in INCLUDE_RE.finditer(raw):
        delim, target = match.group(1), match.group(2)
        line = raw.count("\n", 0, match.start()) + 1
        if delim == "<":
            leaf = target.split("/")[-1].lower()
            if leaf in FORBIDDEN_STL_HEADERS:
                errors.append(f"{label}:{line}: forbidden STL header <{target}>")
            elif target not in ALLOWED_SYSTEM_HEADERS and not target.endswith(".hpp"):
                errors.append(f"{label}:{line}: header <{target}> outside ADR-0012 allowlist")
    for match in FORBIDDEN_STD_TOKENS.finditer(stripped):
        line = stripped.count("\n", 0, match.start()) + 1
        errors.append(f"{label}:{line}: forbidden STL token {match.group(0)}")
    return errors


def run_stl_audit() -> dict:
    # Negative self-test: verify scanner catches synthetic STL violations.
    neg_errors = audit_cpp_text("synthetic.cpp", "#include <vector>\nstd::string s;\n")
    if len(neg_errors) < 2:
        raise RuntimeError(f"STL audit negative self-test failed: {neg_errors}")

    files = sorted(
        p
        for base in (HERE, REPO_ROOT / "engine/scene")
        for p in base.rglob("*")
        if p.suffix.lower() in {".hpp", ".h", ".cpp"}
    )
    if not files:
        raise RuntimeError("No C++ source files found in tests/scene_stress or engine/scene")
    violations = []
    for path in files:
        rel = path.relative_to(REPO_ROOT).as_posix()
        violations.extend(audit_cpp_text(rel, path.read_text(encoding="utf-8-sig")))
    if violations:
        raise RuntimeError("STL audit violations:\n" + "\n".join(violations))
    return {
        "files_checked": [p.relative_to(REPO_ROOT).as_posix() for p in files],
        "violations": 0,
        "negative_self_test": "PASS",
    }


def snapshot_readonly_sources() -> dict[str, str]:
    digests = {}
    for rel_dir in ENGINE_READONLY_DIRS:
        base = REPO_ROOT / rel_dir
        for path in sorted(base.rglob("*")):
            if path.is_file() and (
                path.suffix.lower() in {".cpp", ".hpp", ".h", ".py"} or path.name == "CMakeLists.txt"
            ):
                digests[path.relative_to(REPO_ROOT).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return digests


def run_cmd(out: Path, cmd: list[str], *, cwd: Path | None = None, timeout: int = 300, expected: int | None = 0):
    resolved = [shutil.which(str(cmd[0])) or str(cmd[0]), *[str(c) for c in cmd[1:]]]
    with (out / "commands.log").open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(resolved), file=log, flush=True)
        res = subprocess.run(resolved, cwd=cwd or out, capture_output=True, timeout=timeout)
        stdout = res.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        stderr = res.stderr.decode("utf-8", "replace").replace("\r\n", "\n")
        print(f"exit={res.returncode} stdout_len={len(stdout)} stderr_len={len(stderr)}", file=log)
        if stderr.strip():
            print("STDERR:", stderr[-2000:], file=log)
        if expected is not None and res.returncode != expected:
            raise RuntimeError(
                f"Command failed (exit {res.returncode}): {subprocess.list2cmdline(resolved)}\n"
                f"STDERR:\n{stderr[-3000:]}\nSTDOUT:\n{stdout[-2000:]}"
            )
        return res.returncode, stdout, stderr


def inspect_no_forbidden_imports(text: str, label: str) -> None:
    filtered = "\n".join(
        line for line in text.splitlines() if not line.lstrip().upper().startswith("LOAD ")
    )
    match = FORBIDDEN_IMPORTS.search(filtered)
    if match:
        snippet = filtered[max(0, match.start() - 80) : match.end() + 80]
        raise RuntimeError(f"Forbidden dependency in {label}: {snippet}")


def run_standalone_header_checks(out: Path) -> dict:
    includes = [
        REPO_ROOT / "engine/foundation",
        REPO_ROOT / "engine/scene",
        HERE,
    ]
    headers = [HERE / "stress_support.hpp", *sorted((REPO_ROOT / "engine/scene").rglob("*.hpp"))]
    results = {}
    for label, compiler in (("wasm32", "em++"),):
        checked_headers = []
        for idx, hdr in enumerate(headers):
            probe = out / f"header_check_{idx}_{hdr.stem}.cpp"
            probe.write_text(f'#include "{hdr.as_posix()}"\n', encoding="ascii")
            obj = out / f"header_check_{label}_{idx}_{hdr.stem}.o"
            cmd = [
                compiler,
                "-std=c++20",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fno-exceptions",
                "-fno-rtti",
                "-ffp-contract=off",
                *[f"-I{inc}" for inc in includes],
                "-c",
                str(probe),
                "-o",
                str(obj),
            ]
            run_cmd(out, cmd)
            checked_headers.append(hdr.relative_to(REPO_ROOT).as_posix())
        results[label] = {"status": "PASS", "headers": checked_headers}
    return results


def run_emscripten_sanitizer_selfcheck(out: Path) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    asan_src = probe_dir / "asan_probe.cpp"
    asan_src.write_text(
        "#include <stdlib.h>\n"
        "#include <stdint.h>\n"
        "volatile uint8_t g_sink = 0;\n"
        "int main() {\n"
        "    uint8_t* p = static_cast<uint8_t*>(malloc(8));\n"
        "    if (!p) return 0;\n"
        "    p[0] = 1;\n"
        "    g_sink = p[16];\n"
        "    free(p);\n"
        "    return 0;\n"
        "}\n",
        encoding="ascii",
    )
    asan_js = probe_dir / "asan_probe.js"
    run_cmd(
        out,
        [
            "em++",
            "-std=c++20",
            "-O1",
            "-g",
            "-fno-exceptions",
            "-fno-rtti",
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            str(asan_src),
            "-o",
            str(asan_js),
        ],
    )
    asan_rc, asan_out, asan_err = run_cmd(out, ["node", str(asan_js)], expected=None)
    asan_combined = asan_out + "\n" + asan_err
    asan_caught = asan_rc != 0 and "AddressSanitizer: heap-buffer-overflow" in asan_combined
    if not asan_caught:
        raise RuntimeError(f"Emscripten ASan self-check failed to catch OOB (rc={asan_rc}):\n{asan_combined[-2000:]}")

    ubsan_src = probe_dir / "ubsan_probe.cpp"
    ubsan_src.write_text(
        "#include <stdint.h>\n"
        "volatile int32_t g_x = 2147483647;\n"
        "int main() {\n"
        "    volatile int32_t y = g_x + 1;\n"
        "    return y == 0 ? 1 : 0;\n"
        "}\n",
        encoding="ascii",
    )
    ubsan_js = probe_dir / "ubsan_probe.js"
    run_cmd(
        out,
        [
            "em++",
            "-std=c++20",
            "-O1",
            "-g",
            "-fno-exceptions",
            "-fno-rtti",
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            str(ubsan_src),
            "-o",
            str(ubsan_js),
        ],
    )
    ub_rc, ub_out, ub_err = run_cmd(out, ["node", str(ubsan_js)], expected=None)
    ub_combined = ub_out + "\n" + ub_err
    ub_caught = ub_rc != 0 and "runtime error: signed integer overflow" in ub_combined
    if not ub_caught:
        raise RuntimeError(f"Emscripten UBSan self-check failed to catch overflow (rc={ub_rc}):\n{ub_combined[-2000:]}")

    return {
        "asan_oob_caught": True,
        "asan_exit": asan_rc,
        "ubsan_overflow_caught": True,
        "ubsan_exit": ub_rc,
    }


def parse_suite_output(stdout: str, stderr: str, target_name: str) -> dict:
    if "AddressSanitizer" in stderr or "LeakSanitizer" in stderr or "runtime error:" in stderr:
        raise RuntimeError(f"Sanitizer diagnostic in {target_name}:\n{stderr[-3000:]}")
    if "FAIL " in stderr:
        raise RuntimeError(f"Test failure in {target_name}:\n{stderr[-3000:]}")

    cases = {}
    metrics = {}
    perfs = {}
    tick_hashes = {}
    checkpoints = {}
    stream_sha = None
    mutant_sha = None
    summary_line = None

    for line in stdout.splitlines():
        if line.startswith("CASE_PASS "):
            parts = line.split()
            name = parts[1]
            kv = dict(item.split("=", 1) for item in parts[2:])
            if kv.get("active") != "0" or kv.get("bytes") != "0":
                raise RuntimeError(f"Memory leak in {target_name} {name}: {line}")
            cases[name] = kv
        elif line.startswith("METRIC "):
            parts = line.split()
            metrics[parts[1]] = " ".join(parts[2:])
        elif line.startswith("PERF "):
            parts = line.split()
            perfs[parts[1]] = dict(item.split("=", 1) for item in parts[2:])
        elif line.startswith("TICK_HASH "):
            parts = line.split()
            tick = int(parts[1])
            nbytes = int(parts[2])
            digest = parts[3]
            tick_hashes[tick] = (nbytes, digest)
        elif line.startswith("DET1000_STREAM_SHA256 "):
            parts = line.split()
            stream_sha = (int(parts[1]), parts[2])
        elif line.startswith("DET1000_MUTANT_SHA256 "):
            parts = line.split()
            mutant_sha = (int(parts[1]), parts[2])
        elif line.startswith("CHECKPOINT_HEX "):
            parts = line.split()
            checkpoints[int(parts[1])] = parts[2]
        elif line.startswith("SCENE_STRESS_SUMMARY "):
            summary_line = line

    expected_cases = [
        "SHA256-00",
        "MULTI-01",
        "SCALE-01",
        "SCALE-02",
        "SCALE-03",
        "CYCLE-01",
        "CYCLE-02",
        "DET-01",
        "TX-01",
    ]
    if list(cases.keys()) != expected_cases:
        raise RuntimeError(f"Incomplete cases in {target_name}: got {list(cases.keys())}")
    if summary_line != "SCENE_STRESS_SUMMARY passed=9 total=9 leaks=0":
        raise RuntimeError(f"Unexpected summary in {target_name}: {summary_line}")
    if len(tick_hashes) != 1000 or sorted(tick_hashes.keys()) != list(range(1, 1001)):
        raise RuntimeError(f"Incomplete 1000-tick hashes in {target_name}: count={len(tick_hashes)}")
    if stream_sha is None or mutant_sha is None or stream_sha[1] == mutant_sha[1]:
        raise RuntimeError(f"Missing or colliding stream/mutant digest in {target_name}")

    # Independently verify checkpoint raw bytes match C++ reported per-tick SHA-256!
    for cp_tick, hex_blob in checkpoints.items():
        raw_bytes = bytes.fromhex(hex_blob)
        py_sha = hashlib.sha256(raw_bytes).hexdigest()
        cpp_len, cpp_sha = tick_hashes[cp_tick]
        if len(raw_bytes) != cpp_len or py_sha != cpp_sha:
            raise RuntimeError(
                f"Checkpoint SHA-256 mismatch at tick {cp_tick} in {target_name}: "
                f"py=({len(raw_bytes)},{py_sha}) vs cpp=({cpp_len},{cpp_sha})"
            )

    return {
        "cases": cases,
        "metrics": metrics,
        "perfs": perfs,
        "tick_hashes": tick_hashes,
        "stream_sha256": stream_sha,
        "mutant_sha256": mutant_sha,
        "checkpoints": checkpoints,
    }


def build_and_run_target(out: Path, name: str, *, sanitizer: str = "") -> dict:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    cfg = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        str(HERE),
        "-B",
        str(build_dir),
        f"-DNOVA_ROOT={REPO_ROOT.as_posix()}",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cfg.append(f"-DNOVA_SANITIZER={sanitizer}")

    run_cmd(out, cfg)
    jobs = os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or "4"
    run_cmd(out, ["cmake", "--build", str(build_dir), "--target", "nova_scene_stress", "-j", jobs])

    base = build_dir / "nova_scene_stress"
    linkmap = base.with_suffix(".map")
    imports_text = ""
    if not sanitizer:
        if not linkmap.is_file():
            raise RuntimeError(f"Missing link map: {linkmap}")
        inspect_no_forbidden_imports(wasm_link_names(linkmap.read_text(encoding="utf-8", errors="replace")), f"{name}.map")

    wasm_blob = base.with_suffix(".wasm")
    if not sanitizer:
        _, imports_text, _ = run_cmd(out, ["node", "-e", WASM_IMPORTS_JS, str(wasm_blob)])
        if not imports_text.strip():
            raise RuntimeError(f"Empty Wasm imports in {name}")
        inspect_no_forbidden_imports(imports_text, f"{name}.wasm")
        base.with_suffix(".imports").write_text(imports_text, encoding="utf-8")
    run_cmd_args = ["node", str(base.with_suffix(".js"))]

    _, stdout, stderr = run_cmd(out, run_cmd_args, timeout=300)
    (out / f"{name}.stdout.txt").write_text(stdout, encoding="utf-8")
    (out / f"{name}.stderr.txt").write_text(stderr, encoding="utf-8")

    parsed = parse_suite_output(stdout, stderr, name)
    parsed["imports"] = imports_text.strip()
    print(
        f"TARGET_PASS {name} stream={parsed['stream_sha256'][1][:16]} "
        f"bytes={parsed['stream_sha256'][0]} "
        f"pure_p95_us={parsed['perfs']['det1000_pure_step']['p95_us']} "
        f"full_p95_us={parsed['perfs']['det1000_full_tick']['p95_us']}",
        flush=True,
    )
    return parsed


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args(argv)
    out = args.output.resolve()
    if out.is_relative_to(REPO_ROOT):
        parser.error("Output directory must be outside GameEngine repository")
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    os.environ["TEMP"] = os.environ["TMP"] = str(out)
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    em_cache_raw = os.environ.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out / "em_cache")
    em_cache.mkdir(parents=True, exist_ok=True)
    os.environ["EM_CACHE"] = str(em_cache)

    # 1. Negative dependency check self-test.
    for injected in ("user32.dll", "vulkan-1.dll", "opengl32", "RmlUi", "WebAudio", "Box2D", "daScript"):
        try:
            inspect_no_forbidden_imports(injected, "self-test")
        except RuntimeError:
            continue
        raise RuntimeError(f"Import scanner failed to reject {injected}")

    # 2. Source immutability snapshot before run.
    before_sources = snapshot_readonly_sources()
    (out / "sources_before.json").write_text(json.dumps(before_sources, indent=2), encoding="utf-8")

    # 3. Toolchain versions.
    versions = {"python": sys.version.splitlines()[0].strip()}
    for tool in ("em++", "cmake", "ninja", "node"):
        _, vout, _ = run_cmd(out, [tool, "--version"])
        versions[tool] = vout.splitlines()[0].strip()

    # 4. Zero-STL static audit + standalone header check + Emscripten sanitizer live self-check.
    stl_audit = run_stl_audit()
    header_checks = run_standalone_header_checks(out)
    sanitizer_selfcheck = run_emscripten_sanitizer_selfcheck(out)

    # 5. Three-target Emscripten WASM matrix build & run.
    results = {
        "wasm32_release": build_and_run_target(out, "wasm32_release"),
        "wasm32_asan": build_and_run_target(out, "wasm32_asan", sanitizer="address"),
        "wasm32_ubsan": build_and_run_target(out, "wasm32_ubsan", sanitizer="undefined"),
    }

    # 6. Cross-configuration byte-for-byte parity across all 3 WASM targets.
    ref = results["wasm32_release"]
    for name in ("wasm32_asan", "wasm32_ubsan"):
        cur = results[name]
        if cur["metrics"] != ref["metrics"]:
            raise RuntimeError(f"Metric mismatch wasm32_release vs {name}:\n{ref['metrics']}\nvs\n{cur['metrics']}")
        if cur["stream_sha256"] != ref["stream_sha256"]:
            raise RuntimeError(f"1000-tick stream SHA-256 mismatch wasm32_release vs {name}")
        if cur["mutant_sha256"] != ref["mutant_sha256"]:
            raise RuntimeError(f"Mutant stream SHA-256 mismatch wasm32_release vs {name}")
        if cur["checkpoints"] != ref["checkpoints"]:
            raise RuntimeError(f"Checkpoint canonical hex mismatch wasm32_release vs {name}")
        for tick in range(1, 1001):
            if cur["tick_hashes"][tick] != ref["tick_hashes"][tick]:
                raise RuntimeError(
                    f"Per-tick canonical mismatch at tick {tick} wasm32_release vs {name}: "
                    f"{ref['tick_hashes'][tick]} vs {cur['tick_hashes'][tick]}"
                )

    # 7. Verify zero drift in engine/scene/ and foundation/platform/kernel.
    after_sources = snapshot_readonly_sources()
    if before_sources != after_sources:
        raise RuntimeError("Read-only engine source drift detected!")

    summary = {
        "status": "PASS",
        "versions": versions,
        "stl_audit": stl_audit,
        "standalone_headers": header_checks,
        "sanitizer_selfcheck": sanitizer_selfcheck,
        "readonly_files_verified": len(before_sources),
        "det1000_stream_bytes": ref["stream_sha256"][0],
        "det1000_stream_sha256": ref["stream_sha256"][1],
        "det1000_mutant_sha256": ref["mutant_sha256"][1],
        "checkpoint_sha256": {str(t): ref["tick_hashes"][t][1] for t in (1, 250, 500, 750, 1000)},
        "metrics": ref["metrics"],
        "targets": {
            k: {
                "imports": v["imports"],
                "perfs": v["perfs"],
                "cases_passed": len(v["cases"]),
            }
            for k, v in results.items()
        },
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(
        f"PASS scene_stress 3/3 wasm targets 9/9 cases 1000/1000 ticks identical "
        f"stream_sha256={ref['stream_sha256'][1]} bytes={ref['stream_sha256'][0]} leaks=0"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
