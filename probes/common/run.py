"""Build and replay the M0 baseline in a fresh, task-specific directory."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import ctypes
import datetime
import math
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from replay import (  # noqa: E402
    checks,
    compare,
    consume,
    digest,
    frames,
    is_reparse_point,
    read,
    reject_reparse_ancestors,
    strict_json_dumps,
    strict_json_loads,
    validate_contained_path,
    validate_existing_dir,
    validate_lock,
    validate_output_dir,
    verify,
)

REPO_ROOT = ROOT.parents[1]
FORBIDDEN_ROOTS = (ROOT, REPO_ROOT)
SOURCES = (
    "CMakeLists.txt",
    "baseline.lock.json",
    "input.json",
    "replay.py",
    "run.py",
    "shell.cpp",
    "wasm.cjs",
)
TOOLS = ("cmake", "em++", "g++", "ninja", "node", "objdump")
VERSION_TIMEOUT = 30.0
BUILD_TIMEOUT = 120.0
RUN_TIMEOUT = 120.0
_LINK_FORBIDDEN_RE = re.compile(
    r"(?i:lib(?:std)?c\+\+|libc\+\+abi|msvcp\d+|msvcprt\w*|libcpmt\w*)"
    r"|\b_+Z(?:N[KVR]*)?St|\bstd::"
    r"|\?\$?(?:basic_string|vector|map|unordered_map|set|unordered_set|list|deque|function|shared_ptr|unique_ptr)@[^\s]*std@@"
)


def _child_env(extra=None) -> dict[str, str]:
    env = dict(os.environ)
    if extra:
        env.update(extra)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def _validate_timeout(timeout) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_command(args) -> list[str]:
    if not args:
        raise ValueError("subprocess command must be non-empty")
    command = []
    for idx, item in enumerate(args):
        if item is None:
            raise ValueError(f"subprocess argument at index {idx} is None")
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else str(item)
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess argument at index {idx}: {item!r}")
        if idx == 0:
            if not text.strip():
                raise ValueError("subprocess executable must be non-empty")
            resolved = shutil.which(text) or text
            command.append(resolved)
        else:
            command.append(text)
    if os.name == "nt" and command[0].lower().endswith((".bat", ".cmd")):
        command = ["cmd.exe", "/d", "/c", *command]
    return command


def save(path, data) -> None:
    target = Path(path)
    parent = validate_existing_dir(target.parent, label="output parent")
    safe_target = validate_contained_path(parent, target.name, label=target.name)
    try:
        st = os.lstat(safe_target)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISREG(st.st_mode):
        raise ValueError(f"output target exists and is not a regular file: {safe_target}")
    payload = (strict_json_dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8")
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    fd = os.open(safe_target, flags, 0o644)
    try:
        view = memoryview(payload)
        written = 0
        while written < len(view):
            written += os.write(fd, view[written:])
    finally:
        os.close(fd)


def execute(directory, *args, payload=None, timeout=RUN_TIMEOUT) -> str:
    work_dir = validate_existing_dir(directory, label="working directory")
    command = _validate_command(args)
    valid_timeout = _validate_timeout(timeout)
    log_path = validate_contained_path(work_dir, "commands.log", label="commands.log")
    if payload is not None and not isinstance(payload, str):
        raise ValueError("subprocess payload must be a string or None")
    with log_path.open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(command), file=log, flush=True)
        try:
            proc = subprocess.run(
                command,
                cwd=work_dir,
                env=_child_env(),
                input=payload,
                text=True,
                encoding="utf-8",
                errors="replace",
                stdout=subprocess.PIPE,
                stderr=log,
                shell=False,
                timeout=valid_timeout,
            )
        except subprocess.TimeoutExpired:
            print(f"TIMEOUT after {valid_timeout}s", file=log, flush=True)
            raise
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode:
            raise RuntimeError(f"{args[0]} failed ({proc.returncode}), see {log_path.name}")
        return proc.stdout


def build(directory, target) -> None:
    if target not in ("native", "wasm"):
        raise ValueError(f"unsupported build target: {target!r}")
    work_dir = validate_existing_dir(directory, label="build directory")
    configure = [
        "cmake",
        "-S",
        ROOT,
        "-B",
        target,
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    ]
    if target == "native":
        configure.append("-DCMAKE_CXX_COMPILER=g++")
    else:
        configure.insert(0, "emcmake")
    execute(work_dir, *configure, timeout=BUILD_TIMEOUT)
    execute(work_dir, "cmake", "--build", target, "--verbose", timeout=BUILD_TIMEOUT)
    map_path = validate_contained_path(work_dir, f"{target}/nova_m0.map", label=f"{target} link map")
    verify_link(map_path.read_text(encoding="utf-8", errors="replace"))


def verify_link(report) -> None:
    # Check both static archive inputs and symbols in MinGW / MSVC / wasm-ld maps.
    if not isinstance(report, str) or not report.strip():
        raise ValueError("missing link report")
    match = _LINK_FORBIDDEN_RE.search(report)
    if match:
        raise ValueError(f"STL dependency in link report: {match[0]}")


def native_trace(directory, dll, calls):
    work_dir = validate_existing_dir(directory, label="native trace directory")
    dll_path = Path(dll)
    reject_reparse_ancestors(dll_path, label="native dll")
    if is_reparse_point(dll_path):
        raise ValueError(f"native dll must not be a symlink or junction: {dll_path}")
    symbols = execute(work_dir, "objdump", "-p", dll_path, timeout=VERSION_TIMEOUT)
    verify_link(symbols)
    exports = re.findall(r"\b(nova_\w+)\s*$", symbols, re.M)
    api = ctypes.CDLL(str(dll_path))
    for name, n in (("nova_reset", 0), ("nova_step", 2), ("nova_read", 1)):
        fn = getattr(api, name)
        fn.argtypes = [ctypes.c_int32] * n
        fn.restype = ctypes.c_int32
    return sorted(exports), [int(getattr(api, name)(*args)) for name, *args in calls]


def run(directory, previous=None) -> None:
    out_dir = validate_output_dir(directory, FORBIDDEN_ROOTS, label="--output")
    out_dir = validate_existing_dir(out_dir, label="--output")
    prev_dir = validate_existing_dir(previous, label="--compare") if previous is not None else None

    sources = {name: digest(ROOT / name) for name in sorted(SOURCES)}
    for name in ("baseline.lock.json", "input.json"):
        dest = validate_contained_path(out_dir, name, label=name)
        shutil.copyfile(ROOT / name, dest)
    lock = read(validate_contained_path(out_dir, "baseline.lock.json", label="baseline.lock.json"))
    validate_lock(lock)
    sessions = frames(read(validate_contained_path(out_dir, "input.json", label="input.json")))
    cases = list(checks(sessions))
    calls = [call for _, call, _ in cases]
    save(out_dir / "cases.json", cases)

    tools = {}
    for name in sorted(TOOLS):
        first_line = execute(out_dir, name, "--version", timeout=VERSION_TIMEOUT).splitlines()
        tools[name] = first_line[0] if first_line else ""
    manifest = {
        "checksPerTarget": len(cases),
        "host": platform.platform(),
        "python": platform.python_version(),
        "schema": 1,
        "sources": sources,
        "test": "TEST-001-00",
        "ticks": sum(map(len, sessions.values())),
        "tools": tools,
    }

    build(out_dir, "native")
    dll = validate_contained_path(out_dir, "native/nova_m0.dll", label="native/nova_m0.dll")
    native_exports, native = native_trace(out_dir, dll, calls)
    save(out_dir / "native/results.json", native)
    verify("native", cases, native)

    build(out_dir, "wasm")
    wasm = validate_contained_path(out_dir, "wasm/nova_m0.wasm", label="wasm/nova_m0.wasm")
    wasm_payload = strict_json_dumps({"brotli": lock["brotli"], "calls": calls}, indent=None, sort_keys=True)
    result = strict_json_loads(
        execute(out_dir, "node", ROOT / "wasm.cjs", wasm, payload=wasm_payload, timeout=RUN_TIMEOUT)
    )
    if (
        not isinstance(result, dict)
        or not isinstance(result.get("results"), list)
        or not isinstance(result.get("exports"), list)
        or not all(isinstance(x, str) for x in result["exports"])
        or not isinstance(result.get("brotliVersion"), str)
    ):
        raise ValueError("wasm runner returned invalid JSON payload")
    save(out_dir / "wasm/results.json", result["results"])
    verify("wasm", cases, result["results"])
    manifest["tools"]["brotli"] = result["brotliVersion"]
    manifest["exports"] = {
        "native": sorted(native_exports),
        "wasm": sorted(result["exports"]),
    }
    for target in ("native", "wasm"):
        names = manifest["exports"][target]
        if sorted(n for n in names if n.startswith("nova_")) != sorted(lock["exports"]):
            raise ValueError(f"{target}: unexpected exports {names}")

    artifact_rel_paths = [
        "cases.json",
        "native/nova_m0.dll",
        "wasm/nova_m0.wasm",
        "wasm/nova_m0.wasm.br",
    ]
    for target in ("native", "wasm"):
        for name in ("CMakeCache.txt", "compile_commands.json", "nova_m0.map", "results.json"):
            artifact_rel_paths.append(f"{target}/{name}")
    artifacts = {}
    for rel in sorted(artifact_rel_paths):
        artifact_path = validate_contained_path(out_dir, rel, label=rel)
        artifacts[rel] = {"bytes": artifact_path.stat().st_size, "sha256": digest(artifact_path)}
    manifest["artifacts"] = artifacts

    if sources != {name: digest(ROOT / name) for name in sorted(SOURCES)}:
        raise ValueError("source changed during build")
    save(out_dir / "manifest.json", manifest)

    script = consume(out_dir, "daScript")
    ui = consume(out_dir, "RmlUi")
    if script[0] != ui[0] or script[2] != ui[2] or script[2] != sessions:
        raise ValueError("consumer baseline mismatch")
    if prev_dir is not None:
        compare(prev_dir, out_dir)
        print(f"Reproduced binaries and traces from {prev_dir}")
    print(
        f"PASS TEST-001-00: {len(sessions)} runs, {manifest['ticks']} ticks, "
        f"{len(cases)} checks per target, manifest {script[0]}"
    )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=str, help="new directory, never overwritten")
    parser.add_argument("--compare", type=str, help="check against a previous evidence directory")
    args = parser.parse_args(argv)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    raw_out = args.output if args.output is not None else (
        Path(tempfile.gettempdir()) / "NovaEngine" / "TASK-001-00" / stamp
    )
    try:
        out = validate_output_dir(raw_out, FORBIDDEN_ROOTS, label="--output")
        if out.exists() or is_reparse_point(out):
            raise ValueError(f"--output must be a new directory, never overwritten: {out}")
        previous = validate_existing_dir(args.compare, label="--compare") if args.compare is not None else None
    except ValueError as exc:
        sys.exit(str(exc))
    out.mkdir(parents=True, exist_ok=False)
    print(f"Evidence: {out}", flush=True)
    run(out, previous)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
