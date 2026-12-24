#!/usr/bin/env python3
"""Isolated Emscripten WASM verification for SPEC-009 SUST-03:
- Strict C99 static plugin table lifecycle, v1->v2 reload, ABI mismatch/short-struct rejection,
  and REC-06 rollback/re-register;
- Compatibility matrix (C ABI, Reflection ClassDB::CheckCompatibilityWith,
  Interpreter vs AOT script profiles via nova_packaging, and asset binary headers);
- REC-10 multi-program hot-reload migration interruption (incompatible type & OOM),
  old session continuation, and publish-once recovery with 0 leaks;
- Cross-configuration parity across Emscripten wasm32 (Release, ASan, UBSan),
  plus regression check on tests/abi_compat/verify.py, scripts/check_docs.py, and scripts unit tests.

All build trees, binaries, EM_CACHE, and logs stay outside the repo under:
    $TEMP/nova_sust03_compat_migration  (or --output)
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
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova_sust03_compat_migration"
DEFAULT_TOOLCHAIN_ROOT = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

EXPECTED_MARKERS = (
    "SUST03_CASE01 v1_score=10 v2_migrated_score=35 reload_cycles=5 leaks=0",
    "SUST03_C21 identity_rejected=4 last_restore_rejected=1 old_score=20 new_score=30 swaps=1 leaks=0",
    "SUST03_CASE02 bad_major=REJECTED short_struct=REJECTED rec06_rollback=1 rec06_reregister=1 leaks=0",
    "SUST03_CASE03 reflection_compat=OK script_profiles=OK asset_headers=OK leaks=0",
    "SUST03_CASE04 rec10_type_fail=ROLLED_BACK rec10_oom_fail=ROLLED_BACK old_continue=20 publish_once=2,2,2 v2_score=40 leaks=0",
)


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
    return [ln.rstrip() for ln in text.replace("\r\n", "\n").replace("\r", "\n").splitlines()]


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


def build_envs(out: Path) -> tuple[dict[str, str], dict[str, str]]:
    base = dict(os.environ)
    dn_tools, dn_cache, dn_python = discover_dotnet_emscripten()
    tc_root_raw = base.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if not tc_root_raw and DEFAULT_TOOLCHAIN_ROOT.is_dir():
        tc_root_raw = str(DEFAULT_TOOLCHAIN_ROOT)
        base["NOVA_TOOLCHAIN_ROOT"] = tc_root_raw

    extra_parts: list[str] = []
    if tc_root_raw:
        root_path = Path(tc_root_raw)
        for p in (
            root_path / "emsdk" / "install" / "emscripten",
            root_path / "emsdk" / "install" / "bin",
            root_path / "emsdk" / "upstream" / "emscripten",
            root_path / "emsdk" / "upstream" / "bin",
            root_path,
        ):
            if p.is_dir():
                extra_parts.append(str(p))
        em_cfg = root_path / "emsdk" / ".emscripten"
        if em_cfg.is_file() and not base.get("EM_CONFIG"):
            base["EM_CONFIG"] = str(em_cfg)

    search_path = os.pathsep.join([*extra_parts, base.get("PATH", "")]) if extra_parts else base.get("PATH")
    using_dotnet = False
    if shutil.which("emcc", path=search_path) is None and dn_tools is not None:
        using_dotnet = True
        extra_parts.extend([str(dn_tools / "emscripten"), str(dn_tools / "bin")])
        if dn_python is not None and not base.get("EMSDK_PYTHON"):
            base["EMSDK_PYTHON"] = str(dn_python)

    existing_parts = [p for p in base.get("PATH", "").split(os.pathsep) if p]
    seen = set()
    deduped = []
    for entry in [*extra_parts, *existing_parts]:
        key = os.path.normcase(os.path.normpath(entry))
        if key not in seen:
            seen.add(key)
            deduped.append(entry)
    base["PATH"] = os.pathsep.join(deduped)
    base["EM_WORKAROUND_PYTHON_BUG_34780"] = "1"
    base["TEMP"] = base["TMP"] = base["TMPDIR"] = str(out)
    base["PYTHONDONTWRITEBYTECODE"] = "1"

    node_path = shutil.which("node", path=base.get("PATH")) or "node"

    # Release environment: reuse inherited EM_CONFIG/EM_CACHE or fast frozen dotnet cache.
    rel_env = dict(base)
    if using_dotnet and not rel_env.get("EM_CONFIG") and dn_tools is not None and dn_cache is not None:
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
        rel_env["EM_CONFIG"] = str(rel_cfg)
        rel_env["EM_CACHE"] = str(dn_cache)
        rel_env["EM_FROZEN_CACHE"] = "1"
    elif not rel_env.get("EM_CACHE"):
        rel_cache = out / "em_cache"
        rel_cache.mkdir(parents=True, exist_ok=True)
        rel_env["EM_CACHE"] = str(rel_cache)

    # Sanitizer environment: reuse inherited EM_CACHE directly when all sanitizer libraries
    # are already prebuilt (e.g., env3.ps1), otherwise isolate a writable EM_CACHE.
    san_cache_override = base.get("NOVA_SAN_EM_CACHE", "").strip()
    required_san_libs = (
        "libasan_rt.a",
        "libasan_js.a",
        "libc-asan.a",
        "libc-asan-debug.a",
        "libubsan_rt.a",
        "libsanitizer_common_rt.a",
        "liblsan_common_rt.a",
    )
    rel_cache_path = Path(rel_env["EM_CACHE"]) if rel_env.get("EM_CACHE") else None
    if (
        not san_cache_override
        and rel_cache_path is not None
        and all((rel_cache_path / "sysroot" / "lib" / "wasm32-emscripten" / lib).is_file() for lib in required_san_libs)
    ):
        return rel_env, dict(rel_env)

    san_env = dict(base)
    san_env.pop("EM_FROZEN_CACHE", None)
    san_cache = Path(san_cache_override) if san_cache_override else (out / "em_cache_san")
    seed_candidates: list[Path] = []
    if base.get("EM_CACHE"):
        seed_candidates.append(Path(base["EM_CACHE"]))
    if base.get("NOVA_EM_CACHE_SEED"):
        seed_candidates.append(Path(base["NOVA_EM_CACHE_SEED"]))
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

    return rel_env, san_env


def parse_summary(text: str) -> dict | None:
    match = re.search(
        r"NOVA_SUST03_TESTS summary cases=(\d+) checks=(\d+) failures=(\d+) failed_cases=(\d+)",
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


class Runner:
    def __init__(self, out: Path, env: dict[str, str]):
        self.out = out
        self.env = env
        self.logs = out / "logs"
        self.logs.mkdir(parents=True, exist_ok=True)
        self.checks: list[dict] = []
        self.failures: list[str] = []

    def require(self, cond: bool, msg: str) -> bool:
        self.checks.append({"ok": bool(cond), "message": msg})
        if cond:
            print(f"PASS {msg}", flush=True)
        else:
            print(f"FAIL {msg}", flush=True)
            self.failures.append(msg)
        return bool(cond)

    def run(
        self,
        name: str,
        cmd: list,
        cwd: Path | None = None,
        expected: int | None = 0,
        timeout: int = 300,
        env: dict[str, str] | None = None,
    ):
        values = _validate_cmd(wrap_command(cmd))
        valid_timeout = _validate_timeout(timeout)
        run_env = dict(env if env is not None else self.env)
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
            self.require(False, f"{name}: execution failed: {exc}")
            return None
        (self.logs / f"{name}.log").write_text(
            f"command: {readable}\nexit: {comp.returncode}\n"
            f"--- stdout ---\n{comp.stdout}\n--- stderr ---\n{comp.stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        if expected is not None:
            ok = comp.returncode == expected
            detail = "" if ok else f" stderr={comp.stderr.strip()[-800:]}"
            self.require(ok, f"{name} (exit={comp.returncode}, expected={expected}){detail}")
        return comp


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
    plugin_archive = build_dir / "libnova_sust03_plugins_static.a"
    exe = build_dir / "bin" / "nova_sust03_tests.js"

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

        runner.run(f"{name}_configure", cfg_cmd, timeout=600, env=env)
        runner.run(
            f"{name}_build",
            [tools["cmake"], "--build", build_dir, "--target", "nova_sust03_tests", "--parallel", "6"],
            timeout=600,
            env=env,
        )
    else:
        (build_dir / "bin").mkdir(parents=True, exist_ok=True)
        gen_dir = build_dir / "generated"
        gen_dir.mkdir(parents=True, exist_ok=True)
        binding_dir = REPO_ROOT / "tools" / "binding_generator"
        schema_path = binding_dir / "tests" / "fixtures" / "sample_api_schema.json"
        runner.run(
            f"{name}_generate_identity",
            [sys.executable, "-B", binding_dir / "generate.py", "--schema", schema_path, "--out-dir", gen_dir],
            env=env,
        )

        opt_flags = ["-O1", "-g"] if sanitizer else ["-O2"]
        san_flags = (
            [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-Wno-limited-postlink-optimizations"]
            if sanitizer
            else []
        )
        c99_flags = ["-std=c99", *opt_flags, "-Wall", "-Wextra", "-Werror", "-pedantic", *san_flags]
        cxx20_flags = [
            "-std=c++20",
            *opt_flags,
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fno-exceptions",
            "-fno-rtti",
            "-ffp-contract=off",
            *san_flags,
        ]

        plugin_names = (
            "plugin_v1_c99.c",
            "plugin_v2_c99.c",
            "plugin_bad_major_c99.c",
            "plugin_short_struct_c99.c",
            "plugin_partial_fail_c99.c",
            "plugin_rec06_ok_c99.c",
        )
        plugin_objs: list[Path] = []
        for pname in plugin_names:
            src = HERE / pname
            obj = build_dir / f"{src.stem}.o"
            runner.run(
                f"{name}_cc_{src.stem}",
                [tools["emcc"], *c99_flags, "-I", gen_dir, "-I", HERE, "-I", REPO_ROOT / "engine" / "extension", "-c", src, "-o", obj],
                env=env,
            )
            plugin_objs.append(obj)
        ar_tool = tools["emar"] or tools["llvm-ar"]
        runner.run(f"{name}_ar_plugins", [ar_tool, "rcs", plugin_archive, *plugin_objs], env=env)

        ext_obj = build_dir / "nova_extension.o"
        runner.run(
            f"{name}_cc_nova_extension",
            [
                tools["emcc"],
                *c99_flags,
                "-I",
                REPO_ROOT / "engine" / "extension",
                "-c",
                REPO_ROOT / "engine" / "extension" / "nova_extension.c",
                "-o",
                ext_obj,
            ],
            env=env,
        )

        inc_dirs = [
            gen_dir,
            HERE,
            REPO_ROOT / "engine" / "extension",
            REPO_ROOT / "engine" / "foundation",
            REPO_ROOT / "engine" / "reflection",
            REPO_ROOT / "engine" / "scripting" / "reload",
            REPO_ROOT / "engine" / "packaging",
            REPO_ROOT / "engine" / "asset" / "cook",
        ]
        inc_flags: list = []
        for d in inc_dirs:
            inc_flags.extend(["-I", d])

        cpp_sources = [
            REPO_ROOT / "engine" / "foundation" / "nova_foundation.cpp",
            REPO_ROOT / "engine" / "reflection" / "value" / "variant.cpp",
            REPO_ROOT / "engine" / "reflection" / "registry" / "class_db.cpp",
            REPO_ROOT / "engine" / "reflection" / "registry" / "schema_export.cpp",
            REPO_ROOT / "engine" / "reflection" / "call" / "call.cpp",
            REPO_ROOT / "engine" / "scripting" / "reload" / "reload_types.cpp",
            REPO_ROOT / "engine" / "scripting" / "reload" / "state_schema.cpp",
            REPO_ROOT / "engine" / "scripting" / "reload" / "dependency_graph.cpp",
            REPO_ROOT / "engine" / "scripting" / "reload" / "reload_session.cpp",
            REPO_ROOT / "engine" / "packaging" / "crypto_verify.cpp",
            REPO_ROOT / "engine" / "packaging" / "update_policy.cpp",
            REPO_ROOT / "engine" / "packaging" / "paired_commit.cpp",
            REPO_ROOT / "engine" / "packaging" / "platform_extension.cpp",
            REPO_ROOT / "engine" / "packaging" / "release_checklist.cpp",
            REPO_ROOT / "engine" / "asset" / "cook" / "cooked_bundle.cpp",
            HERE / "test_sust03_main.cpp",
        ]
        cpp_objs: list[Path] = []
        for idx, src in enumerate(cpp_sources):
            obj = build_dir / f"obj_{idx:02d}_{src.stem}.o"
            runner.run(
                f"{name}_cxx_{src.stem}",
                [tools["em++"], *cxx20_flags, *inc_flags, "-c", src, "-o", obj],
                timeout=600,
                env=env,
            )
            cpp_objs.append(obj)

        runner.run(
            f"{name}_link",
            [
                tools["em++"],
                *san_flags,
                *cpp_objs,
                ext_obj,
                plugin_archive,
                "-sENVIRONMENT=node",
                "-sWASM_ASYNC_COMPILATION=0",
                "-sEXIT_RUNTIME=1",
                "-sALLOW_MEMORY_GROWTH=1",
                "-sSTACK_OVERFLOW_CHECK=2",
                f"-Wl,-Map={build_dir / 'nova_sust03_tests.map'}",
                "-o",
                exe,
            ],
            timeout=600,
            env=env,
        )

    runner.require(plugin_archive.is_file(), f"{name} built static C99 plugin archive")
    if plugin_archive.is_file() and tools.get("llvm-nm"):
        nm_res = runner.run(f"{name}_nm_plugins", [tools["llvm-nm"], "-C", plugin_archive], env=env)
        nm_out = nm_res.stdout if nm_res else ""
        has_entries = all(
            sym in nm_out
            for sym in (
                "nova_sust03_v1_entry",
                "nova_sust03_v2_entry",
                "nova_sust03_bad_major_entry",
                "nova_sust03_short_struct_entry",
                "nova_sust03_partial_fail_entry",
                "nova_sust03_rec06_ok_entry",
            )
        )
        runner.require(has_entries, f"{name} static C99 plugin archive exports all 6 entries")

    run_res = runner.run(f"{name}_run", [tools["node"], exe], env=env)

    stdout = run_res.stdout if run_res is not None else ""
    summary = parse_summary(stdout)
    lines = normalize_lines(stdout)
    runtime_line = next((ln for ln in lines if ln.startswith("SUST03_RUNTIME ")), "")
    runner.require(
        summary is not None
        and summary["cases"] == 4
        and summary["failures"] == 0
        and summary["failed_cases"] == 0
        and "NOVA_SUST03_TESTS PASS" in stdout,
        f"{name} suite summary valid: {summary}",
    )
    for marker in EXPECTED_MARKERS:
        runner.require(marker in lines, f"{name} marker: {marker}")

    return {
        "exit": run_res.returncode if run_res else -1,
        "summary": summary,
        "runtime": runtime_line,
        "lines_no_runtime": [ln for ln in lines if not ln.startswith("SUST03_RUNTIME ")],
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--skip-abi-regression", action="store_true")
    args = parser.parse_args(argv)
    try:
        out = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")
    rel_env, san_env = build_envs(out)
    runner = Runner(out, rel_env)

    tools = {
        name: shutil.which(name, path=rel_env.get("PATH"))
        for name in ("emcc", "em++", "emcmake", "emar", "llvm-ar", "llvm-nm", "cmake", "ninja", "node")
    }
    for req in ("emcc", "em++", "node"):
        runner.require(tools[req] is not None, f"tool available: {req} -> {tools[req]}")
    use_cmake = all(tools[k] is not None for k in ("emcmake", "cmake", "ninja"))
    build_mode = "cmake_ninja" if use_cmake else "direct_emcc"
    if not use_cmake:
        missing_build = [k for k in ("emcmake", "cmake", "ninja") if tools[k] is None]
        print(f"NOTE cmake/ninja unavailable ({', '.join(missing_build)}); using direct emcc/em++/emar fallback", flush=True)
        runner.require((tools["emar"] or tools["llvm-ar"]) is not None, "archiver available: emar or llvm-ar")
    if runner.failures:
        return 1

    versions = {"python": sys.version.splitlines()[0].strip()}
    for label in ("emcc", "cmake", "ninja", "node"):
        if tools[label] is None:
            continue
        res = runner.run(f"version_{label}", [tools[label], "--version"])
        if res is not None and res.stdout:
            versions[label] = res.stdout.splitlines()[0].strip()

    # 1. Zero-STL source scan on tests/sust03_compat_migration
    stl_pattern = re.compile(
        r"std::(?!(?:move|forward|swap)\b)|#include\s*<(?:vector|map|array|string|memory|algorithm|span|optional|"
        r"functional|unordered_map|unordered_set|set|list|deque|thread|mutex|chrono|iostream|sstream|"
        r"fstream|filesystem|regex|variant|any)>"
    )
    src_files = sorted([*HERE.glob("*.c"), *HERE.glob("*.h"), *HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    stl_violations = []
    for path in src_files:
        m = stl_pattern.search(path.read_text(encoding="utf-8"))
        if m:
            stl_violations.append(f"{path.name}: {m.group(0)}")
    runner.require(not stl_violations and len(src_files) == 8,
                   f"zero-STL source scan files={len(src_files)} violations={len(stl_violations)}")

    # 2. Build & run 3 Emscripten WASM configurations (Release + ASan + UBSan)
    runs = {
        "wasm32_release": build_and_run_target(runner, out, "wasm32_release", tools, rel_env, use_cmake),
        "wasm32_asan": build_and_run_target(runner, out, "wasm32_asan", tools, san_env, use_cmake, sanitizer="address"),
        "wasm32_ubsan": build_and_run_target(runner, out, "wasm32_ubsan", tools, san_env, use_cmake, sanitizer="undefined"),
    }

    # 3. Cross-configuration parity checks
    ref_summary = runs["wasm32_release"]["summary"]
    ref_lines = runs["wasm32_release"]["lines_no_runtime"]
    for cfg in ("wasm32_release", "wasm32_asan", "wasm32_ubsan"):
        runner.require(runs[cfg]["runtime"] == "SUST03_RUNTIME plugin_mode=wasm_static ptr=4",
                       f"{cfg} runtime mode verified: {runs[cfg]['runtime']}")
    for cfg in ("wasm32_asan", "wasm32_ubsan"):
        runner.require(runs[cfg]["summary"] == ref_summary,
                       f"case/check parity wasm32_release vs {cfg}: {runs[cfg]['summary']}")
        runner.require(runs[cfg]["lines_no_runtime"] == ref_lines,
                       f"normalized output parity wasm32_release vs {cfg}")

    # 4. Regression gate: tests/abi_compat/verify.py
    abi_exit = 0
    if not args.skip_abi_regression:
        abi_out = out / "abi_compat_regression"
        abi_env = dict(rel_env)
        if san_env.get("EM_CACHE") and san_env.get("EM_CACHE") != rel_env.get("EM_CACHE"):
            abi_env["NOVA_SAN_EM_CACHE"] = san_env["EM_CACHE"]
        abi_res = runner.run(
            "abi_compat_regression",
            [sys.executable, "-B", REPO_ROOT / "tests" / "abi_compat" / "verify.py", "--output", abi_out],
            cwd=REPO_ROOT,
            timeout=1800,
            env=abi_env,
        )
        abi_exit = abi_res.returncode if abi_res else -1
        abi_summary_path = abi_out / "verification_summary.json"
        if abi_exit == 0 and abi_summary_path.is_file():
            abi_report = strict_json_loads(abi_summary_path.read_text(encoding="utf-8"))
            runner.require(
                isinstance(abi_report, dict) and abi_report.get("result") == "PASS",
                "abi_compat regression summary JSON strict PASS",
            )

    # 5. Repository docs/STL & scripts unittest gates
    docs_res = runner.run("check_docs", [sys.executable, "-B", "scripts/check_docs.py"], cwd=REPO_ROOT)
    unit_res = runner.run(
        "scripts_unittests",
        [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
        cwd=REPO_ROOT,
        timeout=900,
    )
    unit_text = (unit_res.stdout + "\n" + unit_res.stderr) if unit_res else ""
    ran_m = re.search(r"Ran (\d+) tests?", unit_text)
    ran_count = int(ran_m.group(1)) if ran_m else 0
    runner.require(ran_count >= 54 and "OK" in unit_text, f"scripts unittests count={ran_count}")

    report = {
        "task": "SPEC-009 SUST-03",
        "output_root": str(out),
        "build_mode": build_mode,
        "toolchain_root": rel_env.get("NOVA_TOOLCHAIN_ROOT", ""),
        "em_cache": rel_env.get("EM_CACHE", ""),
        "versions": versions,
        "targets": {
            k: {
                "exit": v["exit"],
                "summary": v["summary"],
                "runtime": v["runtime"],
            }
            for k, v in runs.items()
        },
        "abi_compat_regression_exit": abi_exit,
        "check_docs_exit": docs_res.returncode if docs_res else -1,
        "check_docs_line": docs_res.stdout.strip().splitlines()[-1] if (docs_res and docs_res.stdout.strip()) else "",
        "scripts_unittests_exit": unit_res.returncode if unit_res else -1,
        "scripts_unittests_count": ran_count,
        "checks_total": len(runner.checks),
        "checks_passed": sum(1 for c in runner.checks if c["ok"]),
        "failures": runner.failures,
        "result": "PASS" if not runner.failures else "FAIL",
    }
    summary_path = out / "verification_summary.json"
    summary_text = strict_json_dumps(report) + "\n"
    strict_json_loads(summary_text)
    summary_path.write_text(summary_text, encoding="utf-8", newline="\n")
    print("----")
    print(f"checks={report['checks_passed']}/{report['checks_total']} failures={len(runner.failures)}")
    print(f"Summary: {summary_path}")
    print(f"RESULT {report['result']}")
    return 0 if report["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
