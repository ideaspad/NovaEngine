"""FUZZ-04 cross-replay and four-scale interpreter traversal checks on Emscripten WASM (ADR-0021). Python 3.11+."""
import argparse
from pathlib import Path
import hashlib
import json
import os
import re
import runpy
import shutil
import statistics
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OUT = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "nova-fuzz04"
# Use the locked script suite's archive identities, without invoking its driver or writing to its build.
LOCK = runpy.run_path(str(ROOT / "engine/modules/dascript/verify.py"))
SCALES = (1000, 10000, 20000, 50000)
TICKS = 24

# The hook runs after project() in the existing root build. CMake resolves target
# references at generation time, once Scene and both interpreter bridges exist.
HOOK = """
add_executable(script_core_replay tests/runtime/script_core_replay.cpp)
target_link_libraries(script_core_replay PRIVATE nova_dascript nova_e02_bridge)
target_compile_features(script_core_replay PRIVATE cxx_std_20)
set_target_properties(script_core_replay PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(script_core_replay PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
target_link_options(script_core_replay PRIVATE -O2 -Wl,--gc-sections "-Wl,-Map,${CMAKE_BINARY_DIR}/replay.map")
if(EMSCRIPTEN)
    target_link_options(script_core_replay PRIVATE -fwasm-exceptions -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 -sSTACK_SIZE=2097152)
    set_target_properties(script_core_replay PROPERTIES SUFFIX ".js")
endif()
"""


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def run(log, command, cwd=ROOT):
    args = list(map(str, command))
    print(" ".join(args), flush=True)
    with log.open("wb") as output:
        result = subprocess.run(args, cwd=cwd, stdout=output, stderr=subprocess.STDOUT)
    data = log.read_text(encoding="utf-8", errors="replace")
    require(not result.returncode, f"{log} exit {result.returncode}\n{data[-4000:]}")
    return data


def resolve_archive_dir(cache: Path, target: str) -> Path:
    if (cache / target / "libnova_das_full.a").is_file():
        return cache / target
    if (cache / "libnova_das_full.a").is_file():
        return cache
    env_dir = os.environ.get("NOVA_DAS_ARCHIVE_DIR", "").strip()
    if env_dir:
        candidate = Path(env_dir)
        if (candidate / "libnova_das_full.a").is_file():
            return candidate
    return cache / target


def build(out_dir: Path, target: str = "wasm", das: Path = None, cache_root: Path = None,
          allow_custom: bool = False):
    das = (das or LOCK["DAS"]).resolve()
    cache_root = (cache_root or LOCK["CACHE"]).resolve()
    folder = out_dir / target
    cache = folder / "archives"
    cache.mkdir(parents=True, exist_ok=True)
    archive_src = resolve_archive_dir(cache_root, target)
    verified_sources = LOCK["check_archives"](archive_src, target, allow_custom=allow_custom)
    archive_digests = []
    for source in verified_sources:
        name = source.name
        src_digest = LOCK["digest"](source)
        if not (cache / name).exists() or LOCK["digest"](cache / name) != src_digest:
            shutil.copyfile(source, cache / name)
        require(LOCK["digest"](cache / name) == src_digest, f"incorrect local archive {name}")
        archive_digests.append(src_digest)
    hook = folder / "fuzz04.cmake"
    hook.write_text(HOOK, encoding="utf-8")
    compiler = [shutil.which("emcmake"), "cmake"]
    run(folder / "configure.log", compiler + [
        "-S", ROOT, "-B", folder, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DNOVA_BUILD_FOUNDATION_TESTS=OFF", "-DNOVA_BUILD_RENDERING=OFF", "-DNOVA_BUILD_HEADLESS=ON",
        "-DNOVA_BUILD_DASCRIPT=ON", "-DNOVA_BUILD_SCRIPT_TESTS=ON",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DCMAKE_PROJECT_NovaEngine_INCLUDE={hook.as_posix()}",
        f"-DDASCRIPT_DIR={das.as_posix()}", f"-DNOVA_DAS_ARCHIVE_DIR={cache.as_posix()}"])
    commands = json.loads((folder / "compile_commands.json").read_text(encoding="utf-8"))
    entry, = [c["command"] for c in commands if Path(c["file"]).name == "script_core_replay.cpp"]
    for flag in ("-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"):
        require(flag in entry.split(), f"missing {flag}")
    require(not any(item in entry for item in ("dascript-886801f9", "-fexceptions", "-fwasm-exceptions"))
            and not LOCK["vendor_path_in"](entry, das),
            "private interpreter settings leaked into the replay consumer")
    run(folder / "build.log", ["cmake", "--build", folder, "--target", "script_core_replay", "--parallel", "4"])
    link = (folder / "replay.map").read_text(encoding="utf-8", errors="replace")
    for library in ("nova_scene", "nova_scripting", "nova_c99_mock", "nova_dascript", "nova_e02_bridge", "nova_das_full"):
        require(library in link, f"{target} missing {library} in link map")
    return ["node", folder / "script_core_replay.js"], tuple(archive_digests)


def fnv(data):
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"{value:016x}"


def replay(out_dir: Path, target, exe, mode):
    folder = out_dir / target
    log = run(folder / f"{mode}.log", exe + [mode], folder)
    require("ALLOC count=0 bytes=0 invalid=0 cross=0" in log, f"{target} {mode} allocator")
    faults = [line for line in log.splitlines() if line.startswith("RECOVER ")]
    expected = ["RECOVER panic tick=4 file=res://cross.das line=9 unchanged=1",
                "RECOVER reload tick=9 bindings=2 signals=1 unchanged=1"]
    require(faults == (expected if mode == "recovery" else []), f"{target} {mode} fault coverage: {faults}")
    frames = []
    report = []
    for line in log.splitlines():
        if not line.startswith("TICK "):
            continue
        _, tick, fingerprint, encoded = line.split()
        raw = bytes.fromhex(encoded)
        require(int(tick) == len(frames) + 1 and raw and fingerprint == fnv(raw), f"bad tick {line[:40]}")
        frames.append(raw)
        report.append(dict(tick=int(tick), fnv64=fingerprint, sha256=hashlib.sha256(raw).hexdigest()))
    require(len(frames) == TICKS and len(set(frames)) == TICKS, f"{target} {mode} incomplete timeline")
    require(f"FINAL ticks={TICKS} fnv={report[-1]['fnv64']}" in log, "missing final fingerprint")
    (folder / f"{mode}-final.bin").write_bytes(frames[-1])
    (folder / f"{mode}-ticks.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(target, mode, report[-1], flush=True)
    return frames


def benchmark(out_dir: Path, target, exe, size):
    folder = out_dir / target
    data = run(folder / f"bench-{size}.log", exe + [str(size)], folder)
    require("ALLOC count=0 bytes=0 invalid=0 cross=0" in data, "benchmark allocator")
    chunks = (size + 255) // 256
    total = size * (size - 1) // 2 + size * 3 * 160
    require(f"SUM value={total} dirty={size * 160}" in data, f"incorrect final rows {target} {size}")
    require(f"POOL rows={size} chunks={chunks} single={80*size} batch={80*size} borrows={80*chunks}" in data,
            f"incorrect traversal or borrow count {target} {size}")
    samples = re.findall(rf"^sample {size} pool (single|batch) (\d+) ([0-9.]+)$", data, re.M)
    order = [(mode, str(i)) for i in range(9) for mode in
             (("batch", "single") if i % 2 == 0 else ("single", "batch"))]
    require([(mode, i) for mode, i, _ in samples] == order, "wrong sample sequence")
    summary = re.search(rf"^E02 {size} pool single_us=([0-9.]+) batch_us=([0-9.]+) rounds=160$", data, re.M)
    require(summary, f"missing timing {target} {size}")
    medians = {}
    for name, value in zip(("single", "batch"), summary.groups(), strict=True):
        values = [float(t) for mode, _, t in samples if mode == name]
        require(min(values) > 0 and abs(statistics.median(values) - float(value)) < 0.0006, "incorrect median")
        medians[name] = float(value)
    print(target, size, medians, flush=True)
    return medians


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    LOCK["add_dependency_args"](parser)
    parser.add_argument("--allow-custom-archives", action="store_true",
                        help="Allow locally rebuilt daScript archives when SHA-256 differs from M0 locked hashes")
    parser.add_argument("--output", type=Path, default=OUT)
    args = parser.parse_args()
    out_dir = args.output.resolve()
    das = args.dascript_dir.resolve()
    das_cache = args.das_cache.resolve()
    require(not out_dir.is_relative_to(ROOT) and not out_dir.is_relative_to(das),
            "Output directory must be outside the GameEngine repository and daScript checkout")
    LOCK["check_dascript"](das)
    archive_src = resolve_archive_dir(das_cache, "wasm")
    LOCK["check_archives"](archive_src, "wasm", allow_custom=args.allow_custom_archives)
    if args.preflight_only:
        print(f"PASS preflight wasm daScript={das} archives={archive_src}", flush=True)
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(out_dir), TMP=str(out_dir), TMPDIR=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    os.environ.setdefault("BINARYEN_CORES", "4")
    versions = {}
    for tool in ("em++", "node", "python", "cmake", "ninja"):
        versions[tool] = run(out_dir / f"{tool}.log", [shutil.which(tool), "--version"]).splitlines()[0]
    require(run(out_dir / "revision.log", ["git", "rev-parse", "HEAD"], das).strip() == LOCK["REV"] and
            not run(out_dir / "status.log", ["git", "status", "--porcelain"], das).strip(),
            "expected clean pinned daScript checkout")
    run(out_dir / "docs.log", ["python", "-B", "scripts/check_docs.py"])
    wasm_exe, wasm_hashes = build(out_dir, "wasm", das=das, cache_root=das_cache,
                                  allow_custom=args.allow_custom_archives)
    binaries = {"wasm": wasm_exe}
    reference = None
    for target, exe in binaries.items():
        for mode in ("baseline", "recovery"):
            actual = replay(out_dir, target, exe, mode)
            if reference is None:
                reference = actual
            for tick, (a, b) in enumerate(zip(reference, actual, strict=True), 1):
                if a != b:
                    offset = next((i for i, pair in enumerate(zip(a, b)) if pair[0] != pair[1]), min(len(a), len(b)))
                    raise RuntimeError(f"{target} {mode} divergent tick {tick}, byte {offset}")
    timings = {target: {n: benchmark(out_dir, target, exe, n) for n in SCALES} for target, exe in binaries.items()}
    report = dict(versions=versions, revision=LOCK["REV"], archives={"wasm": wasm_hashes},
                  ticks=TICKS, final_fnv64=fnv(reference[-1]),
                  final_sha256=hashlib.sha256(reference[-1]).hexdigest(),
                  trace_sha256=hashlib.sha256(b"".join(reference)).hexdigest(), median_us=timings)
    (out_dir / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("FUZZ-04 PASS", report, flush=True)


if __name__ == "__main__":
    main()
