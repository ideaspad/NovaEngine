"""Build and replay the M0 baseline in a fresh, task-specific directory."""
import argparse
import ctypes
import datetime
import json
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile

from replay import checks, compare, consume, digest, frames, read, validate_lock, verify

ROOT = Path(__file__).resolve().parent
SOURCES = ("shell.cpp", "CMakeLists.txt", "baseline.lock.json", "input.json",
           "replay.py", "run.py", "wasm.cjs")


def save(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def execute(directory, *args, payload=None):
    command = [shutil.which(args[0]) or args[0], *map(str, args[1:])]
    with (directory / "commands.log").open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(command), file=log, flush=True)
        proc = subprocess.run(command, cwd=directory, input=payload, text=True,
                              encoding="utf-8", errors="replace", stdout=subprocess.PIPE,
                              stderr=log, timeout=120)
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode:
            raise RuntimeError(f"{args[0]} failed ({proc.returncode}), see {log.name}")
        return proc.stdout


def build(directory, target):
    configure = ["cmake", "-S", ROOT, "-B", target, "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    if target == "native":
        configure.append("-DCMAKE_CXX_COMPILER=g++")
    else:
        configure.insert(0, "emcmake")
    execute(directory, *configure)
    execute(directory, "cmake", "--build", target, "--verbose")
    verify_link((directory / target / "nova_m0.map").read_text(encoding="utf-8", errors="replace"))


def verify_link(report):
    # Check both static archive inputs and symbols in MinGW / wasm-ld maps.
    if not report.strip():
        raise ValueError("missing link report")
    match = re.search(r"(?i:lib(?:std)?c\+\+|msvcp\d+)|\b_+Z(?:N[KVR]*)?St|\bstd::", report)
    if match:
        raise ValueError(f"STL dependency in link report: {match[0]}")


def native_trace(directory, dll, calls):
    symbols = execute(directory, "objdump", "-p", dll)
    verify_link(symbols)
    exports = re.findall(r"\b(nova_\w+)\s*$", symbols, re.M)
    api = ctypes.CDLL(str(dll))
    for name, n in (("nova_reset", 0), ("nova_step", 2), ("nova_read", 1)):
        fn = getattr(api, name)
        fn.argtypes = [ctypes.c_int32] * n
        fn.restype = ctypes.c_int32
    return sorted(exports), [getattr(api, name)(*args) for name, *args in calls]


def run(directory, previous):
    sources = {name: digest(ROOT / name) for name in SOURCES}
    for name in ("baseline.lock.json", "input.json"):
        shutil.copyfile(ROOT / name, directory / name)
    lock = read(directory / "baseline.lock.json")
    validate_lock(lock)
    sessions = frames(read(directory / "input.json"))
    cases = list(checks(sessions))
    calls = [call for _, call, _ in cases]
    save(directory / "cases.json", cases)
    manifest = {
        "schema": 1, "test": "TEST-001-00", "sources": sources,
        "host": platform.platform(), "python": platform.python_version(),
        "tools": {name: execute(directory, name, "--version").splitlines()[0]
                  for name in ("cmake", "ninja", "g++", "em++", "node", "objdump")},
        "ticks": sum(map(len, sessions.values())), "checksPerTarget": len(cases),
    }
    build(directory, "native")
    dll = directory / "native/nova_m0.dll"
    native_exports, native = native_trace(directory, dll, calls)
    save(directory / "native/results.json", native)
    verify("native", cases, native)

    build(directory, "wasm")
    wasm = directory / "wasm/nova_m0.wasm"
    result = json.loads(execute(directory, "node", ROOT / "wasm.cjs", wasm,
                                payload=json.dumps({"calls": calls, "brotli": lock["brotli"]})))
    save(directory / "wasm/results.json", result["results"])
    verify("wasm", cases, result["results"])
    manifest["tools"]["brotli"] = result["brotliVersion"]
    manifest["exports"] = {"native": native_exports, "wasm": result["exports"]}
    for target, names in manifest["exports"].items():
        if sorted(n for n in names if n.startswith("nova_")) != sorted(lock["exports"]):
            raise ValueError(f"{target}: unexpected exports {names}")

    artifacts = [dll, wasm, wasm.with_suffix(".wasm.br"), directory / "cases.json"]
    for target in ("native", "wasm"):
        artifacts.extend(directory / target / name for name in
                         ("nova_m0.map", "results.json", "CMakeCache.txt", "compile_commands.json"))
    manifest["artifacts"] = {
        p.relative_to(directory).as_posix(): {"bytes": p.stat().st_size, "sha256": digest(p)}
        for p in artifacts
    }
    if sources != {name: digest(ROOT / name) for name in SOURCES}:
        raise ValueError("source changed during build")
    save(directory / "manifest.json", manifest)
    script = consume(directory, "daScript")
    ui = consume(directory, "RmlUi")
    if script[0] != ui[0] or script[2] != ui[2] or script[2] != sessions:
        raise ValueError("consumer baseline mismatch")
    if previous:
        compare(previous, directory)
        print(f"Reproduced binaries and traces from {previous}")
    print(f"PASS TEST-001-00: {len(sessions)} runs, {manifest['ticks']} ticks, "
          f"{len(cases)} checks per target, manifest {script[0]}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, help="new directory, never overwritten")
    parser.add_argument("--compare", type=Path, help="check against a previous evidence directory")
    args = parser.parse_args()
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    out = (args.output or Path(tempfile.gettempdir()) / "NovaEngine/TASK-001-00" / stamp).resolve()
    if out.is_relative_to(ROOT):
        sys.exit("use an out-of-source evidence directory")
    out.mkdir(parents=True, exist_ok=False)
    print(f"Evidence: {out}", flush=True)
    run(out, args.compare)
