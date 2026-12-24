"""Isolated Emscripten WASM verification for P20 (RmlUi presentation bridge & dynamic UI geometry integration)."""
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
BRIDGE_DIR = REPO_ROOT / "engine" / "bridges" / "ui_presentation"
UI_DIR = REPO_ROOT / "engine" / "ui"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-swarm-p20"
DEFAULT_RMLUI_DIR = Path(
    os.environ.get("RMLUI_SOURCE_DIR")
    or str(Path.home() / ".nova_toolchains/deps/rmlui-58c75153")
)
TOOLCHAIN_ROOT = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or str(Path.home() / ".nova_toolchains"))

OWN_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]

FORBIDDEN_HEADER_RE = re.compile(
    r"(?:[/\\]|^)(?:RmlUi[/\\]|(?:bits/stl_(?:vector|map|tree|algo|list|deque|set|function|queue|stack)\.h|"
    r"bits/basic_string\.h|vector|string|string_view|map|unordered_map|"
    r"unordered_set|set|list|deque|memory|algorithm|functional|optional|variant|span|iostream|"
    r"sstream|fstream|regex|filesystem)(?:[\r\n]|$))",
    re.I | re.M,
)

EXPECTED_UNITS = (
    "P20-01",
    "P20-02",
    "P20-03",
    "P20-04",
    "P20-05",
    "P20-06",
    "P20-07",
    "P20-08",
    "P20-09",
    "P20-10",
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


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
                raise ValueError(f"--output must be out-of-repo ({root}): {candidate}")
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


def build_wasm_env(out_dir: Path) -> dict[str, str]:
    em_cache = Path(os.environ.get("EM_CACHE") or out_dir / "em_cache")
    emsdk = TOOLCHAIN_ROOT / "emsdk"
    if not em_cache.exists() or not any(em_cache.iterdir()):
        src_cache = emsdk / "install/emscripten/cache"
        if not src_cache.is_dir():
            src_cache = emsdk / "upstream/emscripten/cache"
        if src_cache.is_dir():
            shutil.copytree(src_cache, em_cache, ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    em_dir = emsdk / "install/emscripten"
    em_bin = emsdk / "install/bin"
    if not em_dir.exists():
        em_dir = emsdk / "upstream/emscripten"
        em_bin = emsdk / "upstream/bin"
    node_dirs = list((emsdk / "node").glob("*/bin")) if (emsdk / "node").exists() else []
    py_dirs = list((emsdk / "python").glob("*")) if (emsdk / "python").exists() else []
    paths = [str(TOOLCHAIN_ROOT), str(TOOLCHAIN_ROOT / "bin"), str(em_dir), str(em_bin)]
    paths.extend(str(d) for d in node_dirs)
    paths.extend(str(d) for d in py_dirs if d.is_dir())
    if emsdk.exists():
        env["EMSDK"] = str(emsdk)
        env["EM_CONFIG"] = str(emsdk / ".emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["PATH"] = os.pathsep.join(paths) + os.pathsep + env.get("PATH", "")
    return env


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


def run_cmd(out_dir: Path, log_name: str, args: list[str], env: dict[str, str], cwd: Path | None = None,
            timeout: int | float = 300) -> str:
    valid_timeout = _validate_timeout(timeout)
    cmd = [*resolve_tool(str(args[0]), env), *[str(a) for a in args[1:]]]
    _validate_cmd(cmd)
    run_env = dict(env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    proc = subprocess.run(
        cmd,
        cwd=str(cwd or out_dir),
        env=run_env,
        shell=False,
        timeout=valid_timeout,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    (out_dir / f"{log_name}.log").write_bytes(proc.stdout)
    text = proc.stdout.decode(encoding="utf-8", errors="replace").replace("\r", "").strip()
    if proc.returncode != 0:
        print(f"=== FAILED: {log_name} ({' '.join(cmd)}) ===", file=sys.stderr)
        print(text[-6000:], file=sys.stderr)
        proc.check_returncode()
    return text


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    parser.add_argument("--spine-vendor-dir", type=Path, default=None,
                        help="Optional path to official Esoteric spine-runtimes 4.2 checkout for live P20+P16 test")
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    rmlui_dir = args.rmlui_dir.resolve()
    require((rmlui_dir / "CMakeLists.txt").is_file(), f"missing locked RmlUi dir: {rmlui_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    env = build_wasm_env(out_dir)

    # 1. Verify engine/ui/*.hpp was NOT polluted (preserves tests/ui/verify.py invariant!).
    ui_public_headers = sorted(h.name for h in UI_DIR.glob("*.hpp"))
    require(ui_public_headers == ["glyph_atlas.hpp", "ui.hpp", "ui_dom.hpp", "ui_system.hpp"],
            f"engine/ui/*.hpp invariant broken: {ui_public_headers}")

    # 2. Verify every public P20 header compiles standalone with ZERO RmlUi & ZERO STL headers (ADR-0012).
    public_headers = sorted(BRIDGE_DIR.glob("*.hpp"))
    require(len(public_headers) == 4, f"expected 4 P20 public headers, got {[h.name for h in public_headers]}")
    engine_includes = [
        f"-I{REPO_ROOT / 'engine' / p}"
        for p in (
            "bridges/ui_presentation",
            "ui",
            "foundation",
            "scene",
            "camera/2d",
            "rendering/rhi",
            "rendering/core",
            "rendering/renderer_2d",
            "kernel/core",
            "kernel/jobs",
            "platform/core",
        )
    ]
    header_dir = out_dir / "headers"
    header_dir.mkdir(parents=True, exist_ok=True)
    for hdr in public_headers:
        src = hdr.read_text(encoding="utf-8")
        require(re.search(r"#\s*include\s*[<\"].*RmlUi|\bRml::", src) is None, f"RmlUi leakage in {hdr}")
        probe_cpp = header_dir / f"{hdr.stem}_standalone.cpp"
        probe_cpp.write_text(f'#include "{hdr.name}"\n', encoding="utf-8")
        trace = run_cmd(
            out_dir,
            f"header_{hdr.stem}",
            ["em++", *OWN_FLAGS, *engine_includes, "-fsyntax-only", "-H", str(probe_cpp)],
            env,
            timeout=180,
        )
        require(
            hdr.name in trace and FORBIDDEN_HEADER_RE.search(trace) is None,
            f"standalone header {hdr.name} leaked RmlUi/STL header:\n{trace}",
        )
    print(f"PASS header-closure: {len(public_headers)} public headers verified zero-RmlUi & zero-STL")

    # 3. Configure & build nova_p20_tests out-of-tree.
    build_dir = out_dir / "build"
    cfg_cmd = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        str(HERE),
        "-B",
        str(build_dir),
        f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
    ]
    run_cmd(out_dir, "configure", cfg_cmd, env, timeout=300)
    run_cmd(out_dir, "build", ["cmake", "--build", str(build_dir), "--target", "nova_p20_tests", "--parallel", "6"],
            env, timeout=1200)

    # 4. Run nova_p20_tests in Node.js.
    exe_path = build_dir / "nova_p20_tests.js"
    require(exe_path.is_file(), f"missing test binary: {exe_path}")
    test_out = run_cmd(out_dir, "run_tests", ["node", str(exe_path)], env, timeout=180)
    print(test_out, flush=True)

    for unit in EXPECTED_UNITS:
        require(f"PASS {unit} " in test_out, f"missing PASS line for {unit}")
    require("NOVA_P20_TESTS passed_units=10/10 failures=0" in test_out, "P20 summary mismatch")
    print("PASS: P20 RmlUi presentation bridge verified (10/10 units, 0 failures, zero-RmlUi/zero-STL public headers).")

    # 5. Optional live official Esoteric spine-cpp 4.2 + P16 SpineBridge2D -> P20 integration test (MSVC x64).
    spine_live_verified = False
    if args.spine_vendor_dir is not None:
        spine_dir = args.spine_vendor_dir.resolve()
        require((spine_dir / "spine-cpp").is_dir(), f"missing spine-cpp under {spine_dir}")
        vcvars = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
        require(vcvars.is_file(), f"missing MSVC vcvars64.bat at {vcvars}")
        msvc_build = out_dir / "build_spine42_msvc"
        bat_path = out_dir / "run_spine42_msvc.bat"
        bat_path.write_text(
            "@echo off\r\n"
            f'call "{vcvars}" >nul || exit /b 1\r\n'
            f'cmake -G Ninja -S "{HERE}" -B "{msvc_build}" '
            f'-DCMAKE_BUILD_TYPE=Release '
            f'-DRMLUI_SOURCE_DIR="{rmlui_dir.as_posix()}" '
            f'-DNOVA_ENABLE_SPINE=ON '
            f'-DNOVA_SPINE_VENDOR_DIR="{spine_dir.as_posix()}" || exit /b 1\r\n'
            f'cmake --build "{msvc_build}" --target nova_p20_spine42_live_tests --parallel 6 || exit /b 1\r\n'
            f'"{msvc_build / "nova_p20_spine42_live_tests.exe"}" || exit /b 1\r\n',
            encoding="utf-8",
        )
        msvc_cmd = ["cmd", "/c", str(bat_path)]
        _validate_cmd(msvc_cmd)
        msvc_timeout = _validate_timeout(1200)
        msvc_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(out_dir), TMP=str(out_dir))
        proc = subprocess.run(
            msvc_cmd,
            cwd=str(out_dir),
            env=msvc_env,
            shell=False,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=msvc_timeout,
        )
        (out_dir / "spine42_live_msvc.log").write_bytes(proc.stdout)
        spine_out = proc.stdout.decode(encoding="utf-8", errors="replace").replace("\r", "").strip()
        if proc.returncode != 0:
            print("=== FAILED: spine42_live_msvc ===", file=sys.stderr)
            print(spine_out[-6000:], file=sys.stderr)
            proc.check_returncode()
        print(spine_out.splitlines()[-2], flush=True)
        print(spine_out.splitlines()[-1], flush=True)
        require("PASS P20-SPINE42-LIVE mode=OfficialSpineCpp42 " in spine_out, "missing live Spine 4.2 PASS")
        require("NOVA_P20_SPINE42_LIVE_TESTS passed_units=1/1 failures=0" in spine_out, "live Spine 4.2 summary mismatch")
        spine_live_verified = True
        print("PASS: P20 + P16 live official Esoteric spine-cpp 4.2 integration verified (0 failures, 0 leaks).")

    report = {
        "expectedUnits": sorted(EXPECTED_UNITS),
        "package": "P20",
        "publicHeaders": sorted(h.name for h in public_headers),
        "spineLiveVerified": spine_live_verified,
        "status": "PASS",
        "uiPublicHeaders": ui_public_headers,
    }
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    (out_dir / "p20_verify_report.json").write_text(report_text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
