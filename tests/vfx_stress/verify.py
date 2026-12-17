"""Emscripten wasm32 VFX high-throughput & boundary stress verifier."""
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
ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/vfx_stress/run")
DEFAULT_MIRROR = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off".split()
STL_SYMBOLS = r"\bstd::(?:__\w+::)?(?:vector|basic_string\w*|map|set|unordered_\w+|function|shared_ptr|unique_ptr|array|span|tuple|list)<"
FORBIDDEN_STL_SRC = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|is_[\w]+)\b)|"
    r"#\s*include\s*[<\"](?:vector|map|unordered_map|unordered_set|set|array|string|string_view|memory|"
    r"algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|deque|list|queue|stack)[>\"]"
)


def require(condition, detail):
    if not condition:
        raise RuntimeError(str(detail))


def check_zero_stl_text(text):
    return FORBIDDEN_STL_SRC.search(text) is None


def resolve_toolchain():
    mirror = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    if not mirror and DEFAULT_MIRROR.is_dir():
        mirror = str(DEFAULT_MIRROR)
    if mirror:
        mirror_path = Path(mirror)
        for rel in ("emsdk/install/emscripten", "emsdk/upstream/emscripten"):
            em = mirror_path / rel
            if em.is_dir():
                em_bin = em.parent / "bin"
                em_cfg = mirror_path / "emsdk/.emscripten"
                return mirror_path, em, em_bin if em_bin.is_dir() else None, em_cfg if em_cfg.is_file() else None
    em = Path("F:/emsdk/upstream/emscripten")
    em_bin = Path("F:/emsdk/upstream/bin")
    return None, em, em_bin if em_bin.is_dir() else None, None


def parse_perf(line, label):
    match = re.fullmatch(
        r"STRESS_G4_PERF min_ms=(\d+\.\d+) p50_ms=(\d+\.\d+) p95_ms=(\d+\.\d+) "
        r"p99_ms=(\d+\.\d+) max_ms=(\d+\.\d+) mean_ms=(\d+\.\d+) mpps=(\d+\.\d+)",
        line.strip(),
    )
    require(match is not None, f"{label}: invalid STRESS_G4_PERF line: {line}")
    vals = {
        "min_ms": float(match.group(1)),
        "p50_ms": float(match.group(2)),
        "p95_ms": float(match.group(3)),
        "p99_ms": float(match.group(4)),
        "max_ms": float(match.group(5)),
        "mean_ms": float(match.group(6)),
        "mpps": float(match.group(7)),
    }
    require(vals["min_ms"] > 0.0, f"{label}: non-positive min_ms")
    require(
        vals["min_ms"] <= vals["p50_ms"] <= vals["p95_ms"] <= vals["p99_ms"] <= vals["max_ms"],
        f"{label}: broken percentile ordering: {vals}",
    )
    require(vals["mpps"] > 0.0, f"{label}: non-positive mpps")
    return vals


def main():
    parser = argparse.ArgumentParser(description="Verify NovaEngine VFX high-throughput & boundary stress suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), f"output must be out-of-tree: {out}")
    out.mkdir(parents=True, exist_ok=True)

    # 1. ADR-0012 zero-STL source audit with negative & positive self-controls.
    require(
        not check_zero_stl_text("#include <vector>")
        and not check_zero_stl_text("#include <chrono>")
        and not check_zero_stl_text("std::sort(a, b);")
        and check_zero_stl_text("std::move(x); std::atomic<uint64_t> n;"),
        "ADR-0012 scanner self-control failed",
    )
    own_sources = sorted(
        p for p in HERE.rglob("*") if p.suffix.lower() in {".h", ".hpp", ".cpp", ".cc", ".cxx", ".inl"}
    )
    require(len(own_sources) >= 2, f"expected stress sources in {HERE}")
    for src in own_sources:
        require(check_zero_stl_text(src.read_text(encoding="utf-8")), f"forbidden STL usage in {src}")

    # 2. Isolated environment & toolchain discovery.
    mirror, em, em_bin, em_cfg = resolve_toolchain()
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    paths = os.environ.get("PATH", "").split(os.pathsep)
    if mirror is not None:
        paths = [p for p in paths if not p.lstrip('"').upper().startswith("F:")]
        paths.insert(0, str(mirror))
        if em_cfg is not None:
            env["EM_CONFIG"] = str(em_cfg)
    prefix_candidates = [p for p in (em, em_bin, Path(sys.executable).parent) if p is not None and p.is_dir()]
    prefix_paths = [str(p) for p in prefix_candidates]
    env["PATH"] = os.pathsep.join([*prefix_paths, *paths])

    em_cache_raw = env.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out / "em-cache")
    em_cache.mkdir(parents=True, exist_ok=True)
    if not (em_cache / "sysroot").is_dir() and (em / "cache/sysroot").is_dir():
        shutil.copytree(em / "cache", em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("build", "*.lock"))
    env["EM_CACHE"] = str(em_cache)

    commands = []

    def run(label, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        commands.append(subprocess.list2cmdline(cmd))
        (out / "commands.txt").write_text("\n".join(commands) + "\n", encoding="utf-8")
        res = subprocess.run(cmd, cwd=out, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        (out / f"{label}.log").write_bytes(res.stdout)
        text = res.stdout.decode(errors="replace").replace("\r\n", "\n").rstrip("\n")
        if res.returncode:
            print(text[-5000:], flush=True)
        res.check_returncode()
        return text

    print(f"scanned={len(own_sources)} Python={sys.version.split()[0]}", flush=True)
    for tool in ("cmake", "ninja", "node"):
        print(tool, run(tool, tool, "--version").splitlines()[0], flush=True)

    emxx = em / "em++.bat" if (em / "em++.bat").is_file() else "em++"
    emcmake = em / "emcmake.bat" if (em / "emcmake.bat").is_file() else "emcmake"

    ver_info = run("wasm_version", emxx, "--version")
    print(ver_info.splitlines()[0], flush=True)
    require("emcc" in ver_info.lower() or "emscripten" in ver_info.lower(), f"unexpected em++ version: {ver_info}")

    build = out / "wasm"
    run(
        "wasm_configure",
        emcmake,
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        build,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    )
    run(
        "wasm_build",
        "cmake",
        "--build",
        build,
        "--target",
        "nova_vfx_stress",
        "--parallel",
        os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"),
        "--verbose",
    )

    # Audit direct link boundaries.
    link_lines = (build / "links.txt").read_text(encoding="utf-8").splitlines()
    require(len(link_lines) == 2, f"unexpected links.txt: {link_lines}")
    require(link_lines[0] == "nova_foundation;nova_rhi", f"unexpected nova_vfx links: {link_lines[0]}")
    require(link_lines[1] == "nova_vfx;nova_rhi;nova_foundation", f"unexpected stress links: {link_lines[1]}")

    # Audit compile flags on stress test translation unit.
    cc_db = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    stress_units = [u for u in cc_db if Path(u["file"]).resolve().is_relative_to(HERE)]
    require(len(stress_units) == 1, f"expected 1 stress translation unit, got {len(stress_units)}")
    tokens = set(stress_units[0]["command"].split())
    require(set(FLAGS) <= tokens, f"missing required compile flags in {stress_units[0]['file']}")

    # Audit zero-STL symbols in built archives / object files via llvm-nm.
    for artifact in (
        build / "vfx/libnova_vfx.a",
        *sorted(build.rglob("test_vfx_stress.cpp.*o*")),
    ):
        syms = run(f"wasm_nm_{artifact.stem}", "llvm-nm", "-C", artifact)
        require(not re.search(STL_SYMBOLS, syms), f"forbidden STL symbol in {artifact}")

    exe = build / "nova_vfx_stress.js"
    wasm_bin = exe.with_suffix(".wasm")
    script = (
        "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
        "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
    )
    imports = json.loads(run("wasm_imports", "node", "-e", script, wasm_bin))
    require(
        all(item["module"] in {"env", "wasi_snapshot_preview1"} for item in imports),
        f"unexpected wasm imports: {imports}",
    )

    det_outputs = []
    perf_results = []
    for run_idx in range(2):
        label = f"wasm_run_{run_idx + 1}"
        output = run(label, "node", exe)
        print(f"--- {label} ---\n{output}", flush=True)

        lines = output.splitlines()
        perf_lines = [ln for ln in lines if ln.startswith("STRESS_G4_PERF ")]
        det_lines = [ln for ln in lines if not ln.startswith("STRESS_G4_PERF ")]
        require(len(perf_lines) == 1, f"{label}: expected 1 STRESS_G4_PERF line, got {len(perf_lines)}")
        perf_results.append(parse_perf(perf_lines[0], label))

        det_text = "\n".join(det_lines)
        require(re.search(r"^STRESS_G1 .*hot_allocs=0 oom_cases=3 hash=[0-9a-f]{16}$", det_text, re.M), f"{label} G1 fail")
        require(
            re.search(
                r"^STRESS_G2 .*hash2d=[0-9a-f]{16}$", det_text, re.M
            ),
            f"{label} G2 fail",
        )
        require(
            re.search(
                r"^STRESS_G3 pause_parity=1 ui_isolated=1 ws_ribbon_max_jump=\d+\.\d+ hash=[0-9a-f]{16}$",
                det_text,
                re.M,
            ),
            f"{label} G3 fail",
        )
        require(
            re.search(
                r"^STRESS_G4_STATE particles=100000 steps=60 hot_allocs=0 hot_frees=0 .*hash=[0-9a-f]{16}$",
                det_text,
                re.M,
            ),
            f"{label} G4 state fail",
        )
        require(
            re.search(r"^VFX_STRESS_SUMMARY groups=4 checks=\d+ failures=0 leaks=0$", det_text, re.M),
            f"{label} summary fail",
        )
        det_outputs.append(det_text)

    # 3. Strict deterministic output parity check across repeated Emscripten wasm32 runs.
    require(det_outputs[0] == det_outputs[1], "Emscripten wasm32 repeated run deterministic mismatch!")
    digest = hashlib.sha256(det_outputs[0].encode("utf-8")).hexdigest()
    summary = (
        f"PASS wasm32 deterministic SHA256={digest}\n"
        f"wasm_100k   p50={perf_results[0]['p50_ms']:.3f}ms p95={perf_results[0]['p95_ms']:.3f}ms "
        f"mean={perf_results[0]['mean_ms']:.3f}ms mpps={perf_results[0]['mpps']:.2f}\n"
    )
    (out / "result.txt").write_text(summary, encoding="utf-8")
    print(summary, end="", flush=True)


if __name__ == "__main__":
    main()
