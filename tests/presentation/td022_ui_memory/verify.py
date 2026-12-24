#!/usr/bin/env python3
"""TD-022 Standalone UI Dynamic Geometry Slot Reuse Benchmark & Correctness Harness."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-swarm-td-perf" / "td022_ui_memory"
DEFAULT_RMLUI_DIR = Path(
    os.environ.get("RMLUI_SOURCE_DIR")
    or str(Path.home() / ".nova_toolchains/deps/rmlui-58c75153")
)
TOOLCHAIN_ROOT = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or str(Path.home() / ".nova_toolchains"))

BANNED_STL = re.compile(
    r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|queue|stack|optional|variant|any|regex)>",
    re.I,
)


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path = REPO_ROOT) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be outside the repository ({root}): {candidate}")
    return resolved


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


def _validate_timeout(timeout: int | float) -> int | float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _validate_cmd(cmd: list[str]) -> list[str]:
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess argument: {item!r}")
    return cmd


def resolve_tool(name: str, env: dict[str, str]) -> list[str]:
    path_str = env.get("PATH")
    exe = shutil.which(name, path=path_str)
    if exe is None and os.name == "nt":
        for ext in (".bat", ".cmd", ".exe"):
            exe = shutil.which(name + ext, path=path_str)
            if exe is not None:
                break
    exe = exe or name
    if exe.lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", exe]
    return [exe]


def run_cmd(out_dir: Path, log_name: str, args: list[str], env: dict[str, str], timeout: int | float = 300) -> tuple[int, str]:
    valid_timeout = _validate_timeout(timeout)
    cmd = [*resolve_tool(str(args[0]), env), *[str(a) for a in args[1:]]]
    _validate_cmd(cmd)
    run_env = dict(env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    proc = subprocess.run(
        cmd,
        cwd=str(out_dir),
        env=run_env,
        shell=False,
        timeout=valid_timeout,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    text = proc.stdout.decode("utf-8", errors="replace").replace("\r", "")
    (out_dir / f"{log_name}.log").write_text(f"$ {' '.join(cmd)}\nexit={proc.returncode}\n\n{text}", encoding="utf-8")
    return proc.returncode, text


def build_wasm_env(out_dir: Path) -> dict[str, str]:
    em_cache = Path(os.environ.get("EM_CACHE") or out_dir / "em_cache")
    emsdk = Path(os.environ.get("EMSDK") or (TOOLCHAIN_ROOT / "emsdk"))
    if not em_cache.exists() or not any(em_cache.iterdir()):
        for candidate in (emsdk / "install/emscripten/cache", emsdk / "upstream/emscripten/cache"):
            if candidate.is_dir():
                shutil.copytree(candidate, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
                break
        else:
            em_cache.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    em_dir = emsdk / "install/emscripten"
    em_bin = emsdk / "install/bin"
    if not em_dir.exists():
        em_dir = emsdk / "upstream/emscripten"
        em_bin = emsdk / "upstream/bin"
    paths = [str(TOOLCHAIN_ROOT), str(em_dir), str(em_bin)]
    if (emsdk / "node").exists():
        paths.extend(str(d) for d in (emsdk / "node").glob("*/bin"))
    if emsdk.exists():
        env["EMSDK"] = str(emsdk)
        env["EM_CONFIG"] = str(emsdk / ".emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["PATH"] = os.pathsep.join(paths) + os.pathsep + env.get("PATH", "")
    return env


def parse_output(text: str) -> dict:
    parsed: dict = {"live": [], "live_curves": [], "reopen": [], "ab": [], "ab_curves": [], "summary": {}}
    for line in text.splitlines():
        parts = line.strip().split()
        if not parts:
            continue
        tag = parts[0]
        kv = dict(sorted(p.split("=", 1) for p in parts[1:] if "=" in p))
        if tag == "TD022_LIVE":
            parsed["live"].append(kv)
        elif tag == "TD022_LIVE_CURVE":
            parsed["live_curves"].append(kv)
        elif tag == "TD022_REOPEN":
            parsed["reopen"].append(kv)
        elif tag == "TD022_AB":
            parsed["ab"].append(kv)
        elif tag == "TD022_AB_CURVE":
            parsed["ab_curves"].append(kv)
        elif tag == "NOVA_TD022_UI_MEMORY":
            parsed["summary"] = kv
    return parsed


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    parser.add_argument("--toolchain", choices=("msvc", "wasm"), default="msvc")
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    rmlui_dir = args.rmlui_dir.resolve()
    if not (rmlui_dir / "CMakeLists.txt").is_file():
        parser.error(f"missing RMLUI_SOURCE_DIR: {rmlui_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    # Zero-STL static check (ADR-0012).
    cpp_files = sorted(p for p in HERE.rglob("*") if p.is_file() and p.suffix.lower() in {".hpp", ".h", ".cpp", ".c"})
    stl_hits = sorted(
        p.relative_to(REPO_ROOT).as_posix()
        for p in cpp_files
        if BANNED_STL.search(p.read_text(encoding="utf-8"))
    )
    if stl_hits:
        print(f"FAIL zero-STL violations: {stl_hits}", file=sys.stderr)
        return 1
    print(f"PASS zero-STL scan files={len(cpp_files)} violations=0", flush=True)

    build_dir = out_dir / f"build_{args.toolchain}"
    if args.toolchain == "wasm":
        env = build_wasm_env(out_dir)
        cfg_cmd = [
            "emcmake", "cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release", f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
        ]
    else:
        env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
        cfg_cmd = [
            "cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
            f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
        ]

    rc, txt = run_cmd(out_dir, f"{args.toolchain}_cfg", cfg_cmd, env, timeout=300)
    if rc != 0:
        print(txt[-4000:], file=sys.stderr)
        return rc
    print(f"PASS {args.toolchain} configure", flush=True)

    rc, txt = run_cmd(out_dir, f"{args.toolchain}_build",
                      ["cmake", "--build", str(build_dir), "--target", "nova_td022_ui_memory", "--parallel", "6"],
                      env, timeout=1200)
    if rc != 0:
        print(txt[-4000:], file=sys.stderr)
        return rc
    print(f"PASS {args.toolchain} build", flush=True)

    if args.toolchain == "wasm":
        run_args = ["node", str(build_dir / "nova_td022_ui_memory.js")]
    else:
        run_args = [str(build_dir / "nova_td022_ui_memory.exe")]
    rc, run_txt = run_cmd(out_dir, f"{args.toolchain}_run", run_args, env, timeout=180)
    print(run_txt, flush=True)
    if rc != 0:
        return rc

    parsed = parse_output(run_txt)
    ok = (
        "PASS TD022-LIFETIME " in run_txt
        and "PASS TD022-LIVE" in run_txt
        and "PASS TD022-AB" in run_txt
        and parsed["summary"].get("failures") == "0"
    )
    report = {"parsed": parsed, "passed": ok, "toolchain": args.toolchain}
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    (out_dir / "summary.json").write_text(report_text, encoding="utf-8")
    print(f"RESULT {'PASS' if ok else 'FAIL'} toolchain={args.toolchain}", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
