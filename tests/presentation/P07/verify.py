"""Standalone P07 (Presentation Asset Catalog, NPAC/NBL1/NSM1/NAT2/NPTR/NEF1/SPN1) verifier."""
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
ASSET_DIR = ROOT / "engine" / "asset"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti".split()


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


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


def validate_output_dir(raw_output: str | Path, repo_root: Path = ROOT) -> Path:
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
                raise ValueError(f"--output must be out-of-tree ({root}): {candidate}")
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


def discover_emscripten_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    if not shutil.which("em++", path=env.get("PATH")):
        # Prefer C:\nv41sdk if present, else dotnet Emscripten pack (matching engine/asset/verify.py).
        nv41_install_em = Path(r"C:\nv41sdk\emsdk\install\emscripten")
        nv41_em = Path(r"C:\nv41sdk\emsdk\upstream\emscripten")
        dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
        dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
        dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
        if (nv41_install_em / "em++.bat").is_file():
            env["PATH"] = f"{nv41_install_em}{os.pathsep}{Path(r'C:\nv41sdk\emsdk\install\bin')}{os.pathsep}{Path(r'C:\nv41sdk')}{os.pathsep}" + env.get("PATH", "")
            if not env.get("EM_CONFIG") and Path(r"C:\nv41sdk\emsdk\.emscripten").is_file():
                env["EM_CONFIG"] = r"C:\nv41sdk\emsdk\.emscripten"
        elif (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            env["PATH"] = f"{dotnet_sdk / 'emscripten'}{os.pathsep}{dotnet_sdk / 'bin'}{os.pathsep}" + env.get("PATH", "")
            if not env.get("EM_CONFIG") and dotnet_cache.is_dir():
                cfg = out / "emconfig.py"
                node_js = shutil.which("node", path=env.get("PATH")) or "node"
                cfg.write_text(
                    f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
                    f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
                    f"NODE_JS = r'{node_js}'\n"
                    f"CACHE = r'{dotnet_cache}'\n"
                    f"FROZEN_CACHE = True\n",
                    encoding="ascii",
                )
                env["EM_CONFIG"] = str(cfg)
                env["EM_CACHE"] = str(dotnet_cache)
                env["EM_FROZEN_CACHE"] = "1"
            if dotnet_py.is_file():
                env["EMSDK_PYTHON"] = str(dotnet_py)
        elif (nv41_em / "em++.bat").is_file():
            env["PATH"] = f"{nv41_em}{os.pathsep}" + env.get("PATH", "")
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def audit_zero_stl() -> list[str]:
    files = sorted([
        ASSET_DIR / "presentation_catalog.hpp",
        ASSET_DIR / "presentation_catalog.cpp",
        HERE / "test_p07_asset_read.cpp",
        HERE / "test_p07_p01_alignment.cpp",
    ])
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread|this_thread)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|functional|list|deque)>"
    )
    checked: list[str] = []
    for f in files:
        rel = f.relative_to(ROOT).as_posix()
        checked.append(rel)
        text = f.read_text(encoding="utf-8")
        m = pattern.search(text)
        require(m is None, f"ADR-0012 STL violation in {rel}: {m.group(0) if m else ''}")
    return checked


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    out.mkdir(parents=True, exist_ok=True)

    checked_files = audit_zero_stl()
    env = discover_emscripten_env(out)

    def run(name: str, *cmd_args, timeout: int | float = 240) -> str:
        valid_timeout = _validate_timeout(timeout)
        cmd = [str(a) for a in cmd_args]
        cmd[0] = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
        if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        _validate_cmd(cmd)
        run_env = dict(env)
        run_env["PYTHONDONTWRITEBYTECODE"] = "1"
        res = subprocess.run(
            cmd,
            cwd=str(out),
            env=run_env,
            shell=False,
            timeout=valid_timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        (out / f"{name}.log").write_bytes(res.stdout)
        text = res.stdout.decode(errors="replace").replace("\r", "").strip()
        if res.returncode != 0:
            print(text[-4000:], file=sys.stderr)
        res.check_returncode()
        return text

    # 1. Standalone header compile check (ZERO RHI, ZERO Scene, ZERO Spine, ZERO platform headers)
    inc_core = [f"-I{ROOT / 'engine' / 'asset'}", f"-I{ROOT / 'engine' / 'foundation'}"]
    hdr_probe = out / "p07_header_probe.cpp"
    hdr_probe.write_text('#include "presentation_catalog.hpp"\n', encoding="utf-8")
    trace = run("header_probe", "em++", *FLAGS, *inc_core, "-H", "-c", hdr_probe, "-o", out / "p07_header_probe.o", timeout=180)
    require(
        not re.search(
            r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|rhi|kernel|platform|scripting|backends|ui|spine)[/\\\s]?",
            trace,
            re.I,
        ),
        "forbidden upward/platform/RHI/Spine dependency in presentation_catalog.hpp",
    )

    # 2. Configure, build, and run tests/presentation/P07 via CMake + Ninja (Emscripten WASM)
    build_dir = out / "wasm_build"
    run("cmake_configure", "emcmake", "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir, timeout=300)
    run("cmake_build", "cmake", "--build", build_dir, "--target", "nova_p07_asset_read_tests",
        "nova_p07_p01_alignment", "--parallel", "4", timeout=600)

    # 3. Verify libnova_asset.a links ONLY nova_foundation and leaks ZERO STL / RHI / Scene / Spine symbols
    links_txt = (build_dir / "nova_asset" / "asset_links.txt").read_text(encoding="utf-8").strip()
    require(links_txt == "nova_foundation", f"unexpected nova_asset links: {links_txt}")
    symbols = run("asset_symbols", "llvm-nm", "-C", build_dir / "nova_asset" / "libnova_asset.a", timeout=120)
    require(
        not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
        "STL symbol leaked into libnova_asset.a",
    )
    require(
        not re.search(r"nova::(?:rhi|scene|spine)::|spine::", symbols),
        "RHI/Scene/Spine symbol leaked into libnova_asset.a",
    )

    # 4. Run P07 test executables in Node
    output = run("run_p07", "node", build_dir / "nova_p07_asset_read_tests.js", timeout=180)
    print(output)
    require("NOVA_P07_ASSET_READ_TESTS groups=9" in output and "leaks=0" in output, "P07 test assertion mismatch")
    align_out = run("run_p07_p01_align", "node", build_dir / "nova_p07_p01_alignment.js", timeout=180)
    print(align_out)
    require("NOVA_P07_P01_ALIGNMENT PASS" in align_out, "P07<->P01 alignment test failed")

    report = {
        "assetLinks": links_txt,
        "checkedFiles": sorted(checked_files),
        "package": "P07",
        "status": "PASS",
    }
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    (out / "p07_verify_report.json").write_text(report_text, encoding="utf-8")

    print("PASS P07 verification (zero-STL, zero-RHI, zero-Spine, P01-aligned, 9/9 test groups, 0 leaks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
