#!/usr/bin/env python3
"""Reproducible Emscripten WASM Release + ASan/UBSan verification for D5 C ABI
cross-minor binary compatibility (v1.0 / v1.1 / v1.2) under ADR-0024.

Run from repository root with Python 3.11+:
    python -B tests/abi_compat/verify.py

All build trees, probes, binaries and logs are placed outside the repository under
$TEMP/nova_abi_compat (or --output).
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
EXT_DIR = REPO_ROOT / "engine" / "extension"
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova_abi_compat"

NODE_FLAGS = [
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
]


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def _is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def validate_output_dir(raw_output: Path, repo_root: Path) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")

    abs_path = Path(os.path.abspath(text))
    if abs_path == abs_path.parent or not abs_path.name:
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if resolved == resolved.parent or not resolved.name:
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        if resolved.is_relative_to(root) or root.is_relative_to(resolved):
            raise ValueError(f"--output must be outside the GameEngine repository ({root}): {resolved}")

    return resolved


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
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


def _validate_cmd(values: list[str]) -> list[str]:
    if not values or not isinstance(values[0], str) or not values[0] or "\x00" in values[0]:
        raise ValueError(f"invalid subprocess executable: {values[0] if values else None!r}")
    for item in values[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess command argument: {item!r}")
    return values


def normalize_lines(text: str) -> list[str]:
    return text.replace("\r\n", "\n").replace("\r", "\n").splitlines()


def parse_summary(text: str) -> dict | None:
    match = re.search(
        r"NOVA_ABI_COMPAT_TESTS summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)",
        text,
    )
    if not match:
        return None
    return {
        "cases": int(match.group(1)),
        "checks": int(match.group(2)),
        "failures": int(match.group(3)),
        "failed_cases": int(match.group(4)),
    }


def discover_dotnet_emscripten() -> tuple[Path | None, Path | None, Path | None]:
    if os.name != "nt":
        return None, None, None
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return None, None, None
    sdk_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools"), reverse=True)
    for tools_dir in sdk_dirs:
        if (tools_dir / "emscripten" / "emcc.bat").is_file() and (tools_dir / "bin").is_dir():
            ver_prefix = tools_dir.parents[1].name.replace(".Sdk.win-x64", "")
            ver_tag = tools_dir.parent.name
            cache_dir = packs_root / f"{ver_prefix}.Cache.win-x64" / ver_tag / "tools" / "emscripten" / "cache"
            py_exe = packs_root / f"{ver_prefix}.Python.win-x64" / ver_tag / "tools" / "python.exe"
            return (
                tools_dir,
                cache_dir if cache_dir.is_dir() else None,
                py_exe if py_exe.is_file() else None,
            )
    return None, None, None


def build_emscripten_envs(out: Path) -> tuple[dict[str, str], dict[str, str]]:
    base_env = dict(os.environ)
    base_env["TEMP"] = base_env["TMP"] = base_env["TMPDIR"] = str(out)
    base_env["PYTHONDONTWRITEBYTECODE"] = "1"
    base_env["EM_WORKAROUND_PYTHON_BUG_34780"] = "1"

    dn_tools, dn_cache, dn_python = discover_dotnet_emscripten()
    tc_root_raw = base_env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    extra_paths: list[str] = []
    if tc_root_raw:
        tc = Path(tc_root_raw)
        for cand in (
            tc / "emsdk" / "install" / "emscripten",
            tc / "emsdk" / "install" / "bin",
            tc / "emsdk" / "upstream" / "emscripten",
            tc / "emsdk" / "upstream" / "bin",
            tc,
        ):
            if cand.is_dir():
                extra_paths.append(str(cand))
        em_cfg = tc / "emsdk" / ".emscripten"
        if em_cfg.is_file() and not base_env.get("EM_CONFIG"):
            base_env["EM_CONFIG"] = str(em_cfg)

    search_path = os.pathsep.join([*extra_paths, base_env.get("PATH", "")]) if extra_paths else base_env.get("PATH")
    using_dotnet = False
    if shutil.which("emcc", path=search_path) is None and dn_tools is not None:
        using_dotnet = True
        extra_paths.extend([str(dn_tools / "emscripten"), str(dn_tools / "bin")])
        if dn_python is not None and not base_env.get("EMSDK_PYTHON"):
            base_env["EMSDK_PYTHON"] = str(dn_python)

    if extra_paths:
        existing = [p for p in base_env.get("PATH", "").split(os.pathsep) if p]
        seen = set()
        merged = []
        for entry in [*extra_paths, *existing]:
            key = os.path.normcase(os.path.normpath(entry))
            if key not in seen:
                seen.add(key)
                merged.append(entry)
        base_env["PATH"] = os.pathsep.join(merged)

    node_path = shutil.which("node", path=base_env.get("PATH")) or "node"
    release_env = dict(base_env)
    if using_dotnet and not release_env.get("EM_CONFIG") and dn_tools is not None and dn_cache is not None:
        rel_cfg = out / "emconfig_release.py"
        rel_cfg.write_text(
            f"LLVM_ROOT = r'{dn_tools / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dn_tools}'\n"
            f"NODE_JS = r'{node_path}'\n"
            f"CACHE = r'{dn_cache}'\n"
            "FROZEN_CACHE = True\n",
            encoding="ascii",
            newline="\n",
        )
        release_env["EM_CONFIG"] = str(rel_cfg)
        release_env["EM_CACHE"] = str(dn_cache)
        release_env["EM_FROZEN_CACHE"] = "1"
    elif not release_env.get("EM_CACHE"):
        rel_cache = out / "em_cache"
        rel_cache.mkdir(parents=True, exist_ok=True)
        release_env["EM_CACHE"] = str(rel_cache)

    # Sanitizer builds (ASan/UBSan) may compile libc-asan.a / libubsan_rt.a on demand;
    # reuse the inherited EM_CACHE directly when all sanitizer libraries are already
    # prebuilt (e.g., env3.ps1), otherwise isolate a writable EM_CACHE and strip EM_FROZEN_CACHE.
    san_cache_override = base_env.get("NOVA_SAN_EM_CACHE", "").strip()
    required_san_libs = (
        "libasan_rt.a",
        "libasan_js.a",
        "libc-asan.a",
        "libc-asan-debug.a",
        "libubsan_rt.a",
        "libsanitizer_common_rt.a",
        "liblsan_common_rt.a",
    )
    rel_cache_path = Path(release_env["EM_CACHE"]) if release_env.get("EM_CACHE") else None
    if (
        not san_cache_override
        and rel_cache_path is not None
        and all((rel_cache_path / "sysroot" / "lib" / "wasm32-emscripten" / lib).is_file() for lib in required_san_libs)
    ):
        return release_env, dict(release_env)

    san_env = dict(base_env)
    san_env.pop("EM_FROZEN_CACHE", None)
    san_cache = Path(san_cache_override) if san_cache_override else (out / "em_cache_san")
    seed_candidates: list[Path] = []
    if base_env.get("EM_CACHE"):
        seed_candidates.append(Path(base_env["EM_CACHE"]))
    if base_env.get("NOVA_EM_CACHE_SEED"):
        seed_candidates.append(Path(base_env["NOVA_EM_CACHE_SEED"]))
    if tc_root_raw:
        tc = Path(tc_root_raw)
        seed_candidates.extend([
            tc / "emsdk" / "cache",
            tc / "emsdk" / "install" / "emscripten" / "cache",
            tc / "emsdk" / "upstream" / "emscripten" / "cache",
        ])
    if dn_cache is not None:
        seed_candidates.append(dn_cache)
    if not (san_cache / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file():
        san_cache.mkdir(parents=True, exist_ok=True)
        for seed in seed_candidates:
            if seed.resolve() != san_cache.resolve() and (seed / "sysroot" / "lib").is_dir():
                shutil.copytree(
                    seed,
                    san_cache,
                    ignore=shutil.ignore_patterns("cache.lock", "build"),
                    dirs_exist_ok=True,
                )
                break
    # Keep sanity.txt aligned with the local dotnet LLVM_ROOT ONLY when actually
    # using the dotnet-bundled Emscripten SDK (clobbering sanity.txt under an
    # active NOVA_TOOLCHAIN_ROOT / env3.ps1 SDK wipes and rebuilds the sysroot).
    if using_dotnet and dn_tools is not None:
        ver_file = dn_tools / "emscripten" / "emscripten-version.txt"
        if ver_file.is_file():
            em_ver = ver_file.read_text(encoding="utf-8").strip().strip('"')
            (san_cache / "sanity.txt").write_text(f"{em_ver}|{dn_tools / 'bin'}\n", encoding="ascii", newline="\n")
    lock_file = san_cache / "cache.lock"
    if lock_file.exists():
        try:
            lock_file.unlink()
        except OSError:
            pass
    san_env["EM_CACHE"] = str(san_cache)
    if using_dotnet and dn_tools is not None and (
        not san_env.get("EM_CONFIG") or "FROZEN_CACHE" in Path(san_env["EM_CONFIG"]).read_text(encoding="utf-8", errors="ignore")
    ):
        san_cfg = out / "emconfig_san.py"
        san_cfg.write_text(
            f"LLVM_ROOT = r'{dn_tools / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dn_tools}'\n"
            f"NODE_JS = r'{node_path}'\n"
            f"CACHE = r'{san_cache}'\n",
            encoding="ascii",
            newline="\n",
        )
        san_env["EM_CONFIG"] = str(san_cfg)
    elif san_env.get("EM_CONFIG") and Path(san_env["EM_CONFIG"]).is_file():
        orig_cfg = Path(san_env["EM_CONFIG"]).read_text(encoding="utf-8", errors="ignore")
        if "FROZEN_CACHE" in orig_cfg or "CACHE" in orig_cfg:
            lines = [
                ln for ln in orig_cfg.splitlines()
                if not re.match(r"^\s*(?:FROZEN_CACHE|CACHE)\s*=", ln)
            ]
            lines.append(f"CACHE = r'{san_cache}'")
            san_cfg = out / "emconfig_san.py"
            san_cfg.write_text("\n".join(lines) + "\n", encoding="ascii", newline="\n")
            san_env["EM_CONFIG"] = str(san_cfg)

    return release_env, san_env


class Runner:
    def __init__(self, output: Path, default_env: dict[str, str]):
        self.output = output.resolve()
        self.default_env = default_env
        self.logs = self.output / "logs"
        self.logs.mkdir(parents=True, exist_ok=True)
        self.failures: list[str] = []
        self.results: dict[str, dict] = {}

    def fail(self, msg: str):
        self.failures.append(msg)
        print(f"FAIL {msg}", flush=True)

    def require(self, cond: bool, msg: str) -> bool:
        if cond:
            print(f"PASS {msg}", flush=True)
        else:
            self.fail(msg)
        return cond

    def run(
        self,
        name: str,
        cmd: list,
        cwd: Path | None = None,
        expected: int | None = 0,
        timeout: int = 600,
        env: dict[str, str] | None = None,
    ):
        values = _validate_cmd(wrap_command(cmd))
        valid_timeout = _validate_timeout(timeout)
        run_env = dict(env if env is not None else self.default_env)
        run_env["PYTHONDONTWRITEBYTECODE"] = "1"
        readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(shlex.quote(v) for v in values)
        print(f"RUN  {name}: {readable}", flush=True)
        try:
            comp = subprocess.run(
                values,
                cwd=str(cwd) if cwd is not None else None,
                env=run_env,
                shell=False,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=valid_timeout,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            self.fail(f"{name}: execution failed: {exc}")
            self.results[name] = {"exit": -1, "error": str(exc)}
            return None

        (self.logs / f"{name}.log").write_text(
            f"command: {readable}\nexit: {comp.returncode}\n"
            f"--- stdout ---\n{comp.stdout}\n--- stderr ---\n{comp.stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        self.results[name] = {
            "command": readable,
            "exit": comp.returncode,
            "stdout": comp.stdout,
            "stderr": comp.stderr,
        }
        if expected is not None and comp.returncode != expected:
            self.fail(
                f"{name}: exit {comp.returncode}, expected {expected}\n"
                f"stderr: {comp.stderr.strip()[-1200:]}"
            )
        elif expected is not None:
            print(f"PASS {name} (exit {comp.returncode})", flush=True)
        return comp


def run_strict_c99_checks(runner: Runner, out: Path, emcc: str) -> dict:
    c99_dir = out / "c99_standalone"
    if c99_dir.exists():
        shutil.rmtree(c99_dir)
    c99_dir.mkdir(parents=True, exist_ok=True)

    # Pure v1.0 TUs MUST compile with ONLY -I engine/extension (zero access to tests/abi_compat headers).
    v10_only_sources = [
        EXT_DIR / "nova_extension.c",
        EXT_DIR / "mock_c99_lang.c",
        HERE / "plugin_v10_heap.c",
    ]
    v1x_sources = [
        HERE / "layout_freeze_c99.c",
        HERE / "host_v1x_c99.c",
        HERE / "plugin_v11_c99.c",
        HERE / "plugin_v12_c99.c",
    ]

    summary = {"emcc": []}
    for label, compiler in (("emcc", emcc),):
        for src in v10_only_sources:
            obj = c99_dir / f"{label}_v10_{src.stem}.o"
            res = runner.run(
                f"c99_{label}_{src.stem}",
                [
                    compiler,
                    "-std=c99",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    "-I",
                    EXT_DIR,
                    "-c",
                    src,
                    "-o",
                    obj,
                ],
            )
            if res is not None and res.returncode == 0:
                summary[label].append(src.name)
        for src in v1x_sources:
            obj = c99_dir / f"{label}_v1x_{src.stem}.o"
            res = runner.run(
                f"c99_{label}_{src.stem}",
                [
                    compiler,
                    "-std=c99",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-pedantic",
                    "-I",
                    HERE,
                    "-I",
                    EXT_DIR,
                    "-c",
                    src,
                    "-o",
                    obj,
                ],
            )
            if res is not None and res.returncode == 0:
                summary[label].append(src.name)
    return summary


def run_emscripten_sanitizer_selfcheck(
    runner: Runner, out: Path, emcc: str, node: str, san_env: dict[str, str]
) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    if probe_dir.exists():
        shutil.rmtree(probe_dir)
    probe_dir.mkdir(parents=True, exist_ok=True)
    probe_src = HERE / "asan_oob_probe_c99.c"
    info = {}

    # 1) ASan catches the exact pre-fix whole-struct OOB read on v1.0 short heap table
    old_bug_js = probe_dir / "probe_old_bug_asan.js"
    runner.run(
        "probe_asan_old_bug_build",
        [
            emcc,
            "-std=c99",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-DNOVA_PROBE_OLD_BUG",
            "-I",
            HERE,
            "-I",
            EXT_DIR,
            probe_src,
            *NODE_FLAGS,
            "-o",
            old_bug_js,
        ],
        env=san_env,
    )
    old_bug_run = runner.run("probe_asan_old_bug_run", [node, old_bug_js], expected=None, env=san_env)
    old_combined = (old_bug_run.stdout + "\n" + old_bug_run.stderr) if old_bug_run else ""
    asan_caught = (
        old_bug_run is not None
        and old_bug_run.returncode != 0
        and "AddressSanitizer: heap-buffer-overflow" in old_combined
    )
    runner.require(asan_caught, "Emscripten ASan LIVE: caught pre-fix v1.0->v1.2 heap-buffer-overflow read")
    matched_asan = next(
        (ln.strip() for ln in old_combined.splitlines() if "AddressSanitizer: heap-buffer-overflow" in ln),
        "",
    )

    # 2) ASan passes the fixed bounded prefix copy cleanly
    fixed_js = probe_dir / "probe_fixed_copy_asan.js"
    runner.run(
        "probe_asan_fixed_build",
        [
            emcc,
            "-std=c99",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-fsanitize=address",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-DNOVA_PROBE_FIXED_COPY",
            "-I",
            HERE,
            "-I",
            EXT_DIR,
            probe_src,
            *NODE_FLAGS,
            "-o",
            fixed_js,
        ],
        env=san_env,
    )
    fixed_run = runner.run("probe_asan_fixed_run", [node, fixed_js], expected=0, env=san_env)
    fixed_ok = fixed_run is not None and "FIXED_COPY_PASS" in fixed_run.stdout
    runner.require(fixed_ok, "Emscripten ASan PASS: bounded prefix copy passed with 0 OOB and 0 tail bytes")

    # 3) UBSan catches intentional signed integer overflow
    ubsan_js = probe_dir / "probe_ubsan.js"
    runner.run(
        "probe_ubsan_build",
        [
            emcc,
            "-std=c99",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pedantic",
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
            "-DNOVA_PROBE_UBSAN",
            "-I",
            HERE,
            "-I",
            EXT_DIR,
            probe_src,
            *NODE_FLAGS,
            "-o",
            ubsan_js,
        ],
        env=san_env,
    )
    ubsan_run = runner.run("probe_ubsan_run", [node, ubsan_js], expected=None, env=san_env)
    ub_combined = (ubsan_run.stdout + "\n" + ubsan_run.stderr) if ubsan_run else ""
    ubsan_caught = (
        ubsan_run is not None
        and ubsan_run.returncode != 0
        and "runtime error: signed integer overflow" in ub_combined
    )
    runner.require(ubsan_caught, "Emscripten UBSan LIVE: caught intentional signed integer overflow")
    matched_ub = next(
        (ln.strip() for ln in ub_combined.splitlines() if "runtime error: signed integer overflow" in ln),
        "",
    )

    info["asan_old_bug_caught"] = asan_caught
    info["asan_old_bug_exit"] = old_bug_run.returncode if old_bug_run else -1
    info["asan_old_bug_diagnostic"] = matched_asan
    info["asan_fixed_copy_pass"] = fixed_ok
    info["ubsan_caught"] = ubsan_caught
    info["ubsan_exit"] = ubsan_run.returncode if ubsan_run else -1
    info["ubsan_diagnostic"] = matched_ub
    return info


def build_and_run_target(
    runner: Runner,
    out: Path,
    name: str,
    tools: dict[str, str | None],
    env: dict[str, str],
    use_cmake: bool,
    sanitizer: str = "",
) -> dict:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)
    exe = build_dir / "bin" / "nova_abi_compat_tests.js"

    if use_cmake:
        cfg_cmd = [
            tools["emcmake"],
            tools["cmake"],
            "-S",
            HERE,
            "-B",
            build_dir,
            "-G",
            "Ninja",
            f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
        ]
        if sanitizer:
            cfg_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

        runner.run(f"{name}_configure", cfg_cmd, env=env)
        runner.run(f"{name}_build", [tools["cmake"], "--build", build_dir, "--target", "nova_abi_compat_tests"], env=env)
    else:
        (build_dir / "bin").mkdir(parents=True, exist_ok=True)
        opt_flags = ["-O1", "-g"] if sanitizer else ["-O2"]
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        c99_flags = ["-std=c99", *opt_flags, "-Wall", "-Wextra", "-Werror", "-pedantic", *san_flags]
        cxx20_flags = ["-std=c++20", *opt_flags, "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti", *san_flags]

        objs: list[Path] = []
        v10_only = [
            EXT_DIR / "nova_extension.c",
            EXT_DIR / "mock_c99_lang.c",
            HERE / "plugin_v10_heap.c",
        ]
        v1x_srcs = [
            HERE / "layout_freeze_c99.c",
            HERE / "host_v1x_c99.c",
            HERE / "plugin_v11_c99.c",
            HERE / "plugin_v12_c99.c",
        ]
        for src in v10_only:
            obj = build_dir / f"{src.stem}.o"
            runner.run(f"{name}_cc_{src.stem}", [tools["emcc"], *c99_flags, "-I", EXT_DIR, "-c", src, "-o", obj], env=env)
            objs.append(obj)
        for src in v1x_srcs:
            obj = build_dir / f"{src.stem}.o"
            runner.run(
                f"{name}_cc_{src.stem}",
                [tools["emcc"], *c99_flags, "-I", HERE, "-I", EXT_DIR, "-c", src, "-o", obj],
                env=env,
            )
            objs.append(obj)
        main_obj = build_dir / "test_abi_compat_main.o"
        runner.run(
            f"{name}_cxx_main",
            [tools["em++"], *cxx20_flags, "-I", HERE, "-I", EXT_DIR, "-c", HERE / "test_abi_compat_main.cpp", "-o", main_obj],
            env=env,
        )
        objs.append(main_obj)
        runner.run(
            f"{name}_link",
            [
                tools["em++"],
                *san_flags,
                *objs,
                *NODE_FLAGS,
                f"-Wl,-Map={build_dir / 'nova_abi_compat_tests.map'}",
                "-o",
                exe,
            ],
            env=env,
        )

    run_res = runner.run(f"{name}_run", [tools["node"], exe], env=env)

    stdout = run_res.stdout if run_res is not None else ""
    summary = parse_summary(stdout)
    layout_line = next((ln for ln in normalize_lines(stdout) if ln.startswith("ABI_COMPAT_LAYOUT ")), "")
    runner.require(
        summary is not None and summary["failures"] == 0 and summary["cases"] == 5 and "NOVA_ABI_COMPAT_TESTS PASS" in stdout,
        f"{name} suite summary valid: {summary}",
    )
    return {
        "exit": run_res.returncode if run_res else -1,
        "summary": summary,
        "layout": layout_line,
        "lines_no_layout": [ln for ln in normalize_lines(stdout) if not ln.startswith("ABI_COMPAT_LAYOUT ")],
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args(argv)
    try:
        out = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")

    release_env, san_env = build_emscripten_envs(out)
    runner = Runner(out, release_env)
    python = sys.executable
    tools = {
        name: shutil.which(name, path=release_env.get("PATH"))
        for name in ("emcc", "em++", "emcmake", "cmake", "ninja", "node")
    }
    missing_required = [label for label in ("emcc", "em++", "node") if tools[label] is None]
    for label in missing_required:
        runner.fail(f"required tool missing from PATH: {label}")
    if runner.failures:
        return 1

    use_cmake = all(tools[k] is not None for k in ("emcmake", "cmake", "ninja"))
    build_mode = "cmake_ninja" if use_cmake else "direct_emcc"
    if not use_cmake:
        missing_build = [k for k in ("emcmake", "cmake", "ninja") if tools[k] is None]
        print(f"NOTE cmake/ninja unavailable ({', '.join(missing_build)}); using direct emcc/em++ fallback", flush=True)

    versions = {}
    for label in ("emcc", "cmake", "ninja", "node"):
        if tools[label] is None:
            continue
        res = runner.run(f"version_{label}", [tools[label], "--version"])
        if res is not None and res.stdout:
            versions[label] = res.stdout.splitlines()[0].strip()
    versions["python"] = sys.version.splitlines()[0].strip()

    # 1. Strict C99 standalone compile checks (emcc)
    c99_summary = run_strict_c99_checks(runner, out, tools["emcc"])

    # 2. Emscripten ASan/UBSan LIVE self-check (old OOB caught vs fixed copy clean)
    selfcheck = run_emscripten_sanitizer_selfcheck(runner, out, tools["emcc"], tools["node"], san_env)

    # 3. Full matrix across Emscripten wasm32 Release, wasm32 ASan, wasm32 UBSan (ADR-0024)
    runs = {
        "wasm32_release": build_and_run_target(
            runner, out, "wasm32_release", tools, release_env, use_cmake
        ),
        "wasm32_asan": build_and_run_target(
            runner, out, "wasm32_asan", tools, san_env, use_cmake, sanitizer="address"
        ),
        "wasm32_ubsan": build_and_run_target(
            runner, out, "wasm32_ubsan", tools, san_env, use_cmake, sanitizer="undefined"
        ),
    }

    # 4. Cross-configuration parity checks (Release vs ASan/UBSan)
    ref_summary = runs["wasm32_release"]["summary"]
    ref_lines = runs["wasm32_release"]["lines_no_layout"]
    for cfg in ("wasm32_asan", "wasm32_ubsan"):
        runner.require(
            runs[cfg]["summary"] == ref_summary,
            f"case/check count parity wasm32_release vs {cfg}: {runs[cfg]['summary']}",
        )
        runner.require(
            runs[cfg]["lines_no_layout"] == ref_lines,
            f"output parity wasm32_release vs {cfg} (excluding pointer-width layout line)",
        )

    for cfg in ("wasm32_release", "wasm32_asan", "wasm32_ubsan"):
        runner.require(
            runs[cfg]["layout"]
            == "ABI_COMPAT_LAYOUT ptr=4 init_req=20 init_v10=28 init_v11=36 init_v12=56 table_req=64 table_v10=64 table_v11=76 table_v12=96",
            f"frozen wasm32 layout exact ({cfg}): {runs[cfg]['layout']}",
        )

    # 5. Repository docs / STL & script tests
    docs_res = runner.run("check_docs", [python, "-B", REPO_ROOT / "scripts" / "check_docs.py"], cwd=REPO_ROOT)
    scripts_res = runner.run(
        "scripts_unittests",
        [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
        timeout=900,
    )
    if scripts_res is not None and scripts_res.returncode != 0 and "No module named 'brotli'" in (scripts_res.stderr or ""):
        print("HINT scripts_unittests requires Python 'brotli' module (pip install brotli)", flush=True)

    report = {
        "output_root": str(out),
        "build_mode": build_mode,
        "versions": versions,
        "strict_c99_compiled": c99_summary,
        "sanitizer_selfcheck": selfcheck,
        "targets": {
            k: {"exit": v["exit"], "summary": v["summary"], "layout": v["layout"]}
            for k, v in runs.items()
        },
        "check_docs_exit": docs_res.returncode if docs_res else -1,
        "check_docs_line": docs_res.stdout.strip().splitlines()[-1] if (docs_res and docs_res.stdout.strip()) else "",
        "scripts_unittests_exit": scripts_res.returncode if scripts_res else -1,
        "failures": runner.failures,
        "result": "PASS" if not runner.failures else "FAIL",
    }
    summary_path = out / "verification_summary.json"
    summary_text = strict_json_dumps(report) + "\n"
    strict_json_loads(summary_text)
    summary_path.write_text(summary_text, encoding="utf-8", newline="\n")
    print("----")
    print(f"Summary: {summary_path}")
    print(f"RESULT {report['result']}")
    return 0 if report["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
