#!/usr/bin/env python3
"""Isolated Emscripten WASM acceptance for M4 TASK-005-03 (RELOAD-01..03, HOT-01..02, ADR-0021).

Builds and runs nova_reload_tests and nova_reload_purity_probe on Emscripten
wasm32/Node 3.1.41, verifies standalone public header compilation, zero-STL
source/header/archive checks, wasm imports, deterministic normalized output,
zero leaks and repository docs/unit gates.
All artifacts stay under --output (default C:/AA/.temp/NovaEngine/TASK-005-03/reload-20261215).
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
LIB_DIR = ROOT / "engine" / "scripting" / "reload"
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova_reload"
FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
TARGETS = ("nova_reload_tests", "nova_reload_purity_probe")
PUBLIC_HEADERS = ("reload_types.hpp", "state_schema.hpp", "dependency_graph.hpp", "reload_session.hpp", "reload.hpp")
EXPECTED_GROUPS = [
    "PASS RELOAD-01 closure=10,11,20,30 programs=100,200,300 missing=MISSINGDEPENDENCY "
    "unresolved=MISSINGDEPENDENCY live_untouched=1",
    "PASS RELOAD-02 preserved=2 added=1 dropped=1 dropped_id=10 type_change_rejected=1 "
    "exact_type_rejected=1 live_corruption=0",
    "PASS RELOAD-03 last_bind_failure_rolls_back=1 last_migration_failure_rolls_back=1 "
    "drain_required=1 tick_boundary=1 atomic_versions=2,2,2",
    "HOT-01 success score=10->30 combo=1 version=2 old_calls=1 new_calls=1",
    "HOT-01 failure score=20 version=1 old_only=1 candidate_calls=0",
    "HOT-02 reload drained=2 ghost_calls=0 new_calls=2 state=13 version=2",
    "HOT-02 cancel live_version=1 callback_active=1 candidate_calls=0 state=8",
]
WASM_IMPORTS_SCRIPT = """const fs=require('fs');
const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));
console.log(JSON.stringify(WebAssembly.Module.imports(mod)))"""


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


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
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _is_root_path(path: Path) -> bool:
    return path == path.parent or (bool(path.anchor) and path == Path(path.anchor)) or len(path.parts) <= 1


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")


def validate_output_dir(raw_output: Path | str, repo_root: Path = ROOT) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"--output must not use device path prefix: {raw_output}")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                st_cur = os.lstat(cur)
            except (FileNotFoundError, NotADirectoryError):
                st_cur = None
            if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
                raise ValueError(f"--output path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized)
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    roots = [repo_root.resolve()]
    if repo_root.parent != repo_root and (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be outside the repository ({root}): {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw):
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent=2) -> str:
    return json.dumps(obj, indent=indent, allow_nan=False)


def _validate_timeout(timeout) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd) -> list[str]:
    if isinstance(cmd, (str, bytes, bytearray)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    values = [str(item) for item in cmd]
    if not values[0].strip() or "\x00" in values[0]:
        raise ValueError(f"invalid subprocess executable: {values[0]!r}")
    for item in values[1:]:
        if "\x00" in item:
            raise ValueError(f"invalid subprocess argument containing NUL: {item!r}")
    return values


def _child_env(env) -> dict[str, str]:
    child = dict(os.environ if env is None else env)
    child["PYTHONDONTWRITEBYTECODE"] = "1"
    return child


def which_tool(name, env):
    return shutil.which(name, path=env.get("PATH")) or name


def _dotnet_emscripten_dirs():
    if os.name != "nt":
        return None
    pack_root = Path(r"C:\Program Files\dotnet\packs")
    if not pack_root.is_dir():
        return None
    sdk_dirs = sorted(pack_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64/*/tools"), reverse=True)
    for tools_dir in sdk_dirs:
        em_dir = tools_dir / "emscripten"
        bin_dir = tools_dir / "bin"
        if (em_dir / "em++.bat").is_file() and bin_dir.is_dir():
            ver_name = tools_dir.parent.parent.name
            cache_pack = pack_root / ver_name.replace(".Sdk.", ".Cache.") / tools_dir.parent.name / "tools" / "emscripten" / "cache"
            py_pack = pack_root / ver_name.replace(".Sdk.", ".Python.") / tools_dir.parent.name / "tools" / "python.exe"
            return tools_dir, em_dir, bin_dir, cache_pack, py_pack
    return None


def build_env(out):
    env = dict(os.environ)
    if os.name == "nt":
        existing_path = env.get("PATH", "")
        tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        if not tc_root and (Path.home() / ".nova_toolchains").is_dir():
            tc_root = str(Path.home() / ".nova_toolchains")
        if tc_root:
            root_path = Path(tc_root)
            candidates = [
                root_path / "emsdk" / "install" / "emscripten",
                root_path / "emsdk" / "install" / "bin",
                root_path / "emsdk" / "upstream" / "emscripten",
                root_path / "emsdk" / "upstream" / "bin",
                root_path / "bin",
                root_path,
            ]
            em_cfg = root_path / "emsdk" / ".emscripten"
            if em_cfg.is_file():
                env["EM_CONFIG"] = str(em_cfg)
            tc_parts = [str(p) for p in candidates if p.is_dir()]
            existing_parts = [
                p for p in existing_path.split(os.pathsep)
                if p and not p.strip(' "').upper().startswith("F:")
            ]
            ordered = [*tc_parts, *existing_parts]
        else:
            existing_parts = [p for p in existing_path.split(os.pathsep) if p]
            fallbacks = [
                str(p) for p in (
                    Path(r"F:\emsdk\upstream\emscripten"),
                    Path(r"F:\emsdk\upstream\bin"),
                    Path(r"F:\ninja-win"),
                ) if p.is_dir()
            ]
            ordered = [*existing_parts, *fallbacks]
        seen = set()
        deduped = []
        for entry in ordered:
            key = os.path.normcase(os.path.normpath(entry))
            if key not in seen:
                seen.add(key)
                deduped.append(entry)
        env["PATH"] = os.pathsep.join(deduped)
        dn = _dotnet_emscripten_dirs()
        if dn is not None and not env.get("EMSDK_PYTHON") and dn[4].is_file():
            env["EMSDK_PYTHON"] = str(dn[4])
        if not shutil.which("em++", path=env["PATH"]) and dn is not None:
            tools_dir, em_dir, bin_dir, cache_pack, _py_pack = dn
            env["PATH"] = os.pathsep.join([str(em_dir), str(bin_dir), env["PATH"]])
            if not env.get("EM_CONFIG") and cache_pack.is_dir():
                cfg_path = out / "emconfig.py"
                node_exe = shutil.which("node", path=env["PATH"]) or r"C:\Program Files\nodejs\node.exe"
                cfg_path.write_text(
                    f"LLVM_ROOT = r'{bin_dir}'\n"
                    f"BINARYEN_ROOT = r'{tools_dir}'\n"
                    f"NODE_JS = r'{node_exe}'\n"
                    f"CACHE = r'{cache_pack}'\n"
                    f"FROZEN_CACHE = True\n",
                    encoding="ascii", newline="\n")
                env["EM_CONFIG"] = str(cfg_path)
                env["EM_CACHE"] = str(cache_pack)
                env["EM_FROZEN_CACHE"] = "1"
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def run_logged(logs_dir, name, command, cwd, env, timeout=300):
    values = _validate_cmd(wrap_command(command))
    valid_timeout = _validate_timeout(timeout)
    run_env = _child_env(env)
    readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(values)
    try:
        completed = subprocess.run(
            values,
            cwd=str(cwd),
            env=run_env,
            shell=False,
            capture_output=True,
            timeout=valid_timeout,
        )
        stdout = completed.stdout.decode("utf-8", "replace")
        stderr = completed.stderr.decode("utf-8", "replace")
        code = completed.returncode
    except (OSError, subprocess.TimeoutExpired) as exc:
        stdout, stderr, code = "", str(exc), -1
    (logs_dir / f"{name}.log").write_text(
        f"command: {readable}\nexit: {code}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
        encoding="utf-8", newline="\n")
    return code, stdout, stderr


def normalize(text):
    return "\n".join(line.rstrip() for line in text.replace("\r\n", "\n").replace("\r", "\n").strip().splitlines())


def snapshot_sources():
    result = {}
    for base in (LIB_DIR, HERE):
        for path in sorted(base.rglob("*")):
            if path.is_file() and "__pycache__" not in path.parts:
                result[path.relative_to(ROOT).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return result


def parse_summary(text):
    match = re.search(r"NOVA_RELOAD_TESTS groups=(\d+) checks=(\d+) failures=(\d+) leaks=(\d+)", text)
    if not match:
        return None
    return {"groups": int(match.group(1)), "checks": int(match.group(2)), "failures": int(match.group(3)),
            "leaks": int(match.group(4))}


def parse_reload_cmake_links():
    cmake_text = (LIB_DIR / "CMakeLists.txt").read_text(encoding="utf-8")
    match = re.search(r"target_link_libraries\s*\(\s*nova_script_reload\s+PUBLIC\s+([^)]+)\)", cmake_text, re.S)
    if not match:
        return ""
    tokens = [tok for tok in match.group(1).split() if tok]
    return ";".join(tokens)


def build_direct_empp(logs_dir, build, env):
    empp = which_tool("em++", env)
    llvm_ar = shutil.which("llvm-ar", path=env.get("PATH")) or shutil.which("emar", path=env.get("PATH")) or "llvm-ar"
    obj_dir = build / "obj"
    reload_dir = build / "reload"
    bin_dir = build / "bin"
    for d in (obj_dir, reload_dir, bin_dir):
        d.mkdir(parents=True, exist_ok=True)
    inc_foundation = ROOT / "engine" / "foundation"
    inc_reflection = ROOT / "engine" / "reflection"
    compile_db = []

    def compile_tu(label, src, includes):
        obj = obj_dir / f"{label}.o"
        cmd = [empp, *FLAGS, "-ffp-contract=off", *[f"-I{inc}" for inc in includes], "-c", src, "-o", obj]
        code, stdout, stderr = run_logged(logs_dir, f"direct_cc_{label}", cmd, build, env)
        if code != 0:
            return None, f"{label}: {(stderr + stdout)[-1200:]}"
        compile_db.append({
            "directory": str(build),
            "command": " ".join(str(x) for x in cmd),
            "file": str(src),
        })
        return obj, None

    def make_archive(label, archive_path, objs):
        if archive_path.exists():
            archive_path.unlink()
        code, stdout, stderr = run_logged(logs_dir, f"direct_ar_{label}", [llvm_ar, "rcs", archive_path, *objs], build, env)
        if code != 0:
            return f"ar {label}: {(stderr + stdout)[-1200:]}"
        return None

    f_obj, err = compile_tu("foundation", inc_foundation / "nova_foundation.cpp", [inc_foundation])
    if err:
        return False, err
    f_lib = build / "libnova_foundation.a"
    err = make_archive("foundation", f_lib, [f_obj])
    if err:
        return False, err

    refl_srcs = [
        ("refl_variant", inc_reflection / "value" / "variant.cpp"),
        ("refl_class_db", inc_reflection / "registry" / "class_db.cpp"),
        ("refl_schema_export", inc_reflection / "registry" / "schema_export.cpp"),
        ("refl_call", inc_reflection / "call" / "call.cpp"),
    ]
    refl_objs = []
    for label, src in refl_srcs:
        obj, err = compile_tu(label, src, [inc_reflection, inc_foundation])
        if err:
            return False, err
        refl_objs.append(obj)
    r_lib = build / "libnova_reflection.a"
    err = make_archive("reflection", r_lib, refl_objs)
    if err:
        return False, err

    reload_srcs = [
        ("reload_types", LIB_DIR / "reload_types.cpp"),
        ("state_schema", LIB_DIR / "state_schema.cpp"),
        ("dependency_graph", LIB_DIR / "dependency_graph.cpp"),
        ("reload_session", LIB_DIR / "reload_session.cpp"),
    ]
    reload_objs = []
    for label, src in reload_srcs:
        obj, err = compile_tu(label, src, [LIB_DIR, inc_reflection, inc_foundation])
        if err:
            return False, err
        reload_objs.append(obj)
    sr_lib = reload_dir / "libnova_script_reload.a"
    err = make_archive("script_reload", sr_lib, reload_objs)
    if err:
        return False, err

    (reload_dir / "reload_links.txt").write_text(parse_reload_cmake_links(), encoding="utf-8", newline="\n")

    target_srcs = (
        ("nova_reload_tests", HERE / "test_reload.cpp"),
        ("nova_reload_purity_probe", HERE / "purity_probe.cpp"),
    )
    for target, src in target_srcs:
        obj, err = compile_tu(target, src, [HERE, LIB_DIR, inc_reflection, inc_foundation])
        if err:
            return False, err
        link_cmd = [
            empp, "-O2", obj, sr_lib, r_lib, f_lib,
            "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1",
            "-sSTACK_OVERFLOW_CHECK=2", "-sALLOW_MEMORY_GROWTH=1",
            f"-Wl,-Map={build / (target + '.map')}",
            "-o", bin_dir / f"{target}.js",
        ]
        code, stdout, stderr = run_logged(logs_dir, f"direct_link_{target}", link_cmd, build, env)
        if code != 0:
            return False, f"link {target}: {(stderr + stdout)[-1200:]}"

    (build / "compile_commands.json").write_text(strict_json_dumps(compile_db, indent=2) + "\n", encoding="utf-8", newline="\n")
    return True, ""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--skip-repo-checks", action="store_true")
    args = parser.parse_args()
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")
    for name in ("wasm", "header_probes", "logs", "outputs"):
        target = out / name
        if _is_reparse_point(target):
            parser.error(f"output subdirectory must not be a symlink or NTFS junction: {target}")
        if target.exists():
            shutil.rmtree(target)
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    (out / "outputs").mkdir(parents=True, exist_ok=True)
    env = build_env(out)
    before = snapshot_sources()
    (out / "sources_before.json").write_text(strict_json_dumps(before, indent=2), encoding="utf-8", newline="\n")

    checks = []
    failures = []

    def record(condition, message):
        checks.append({"ok": bool(condition), "message": message})
        if condition:
            print(f"PASS {message}")
        else:
            print(f"FAIL {message}")
            failures.append(message)
        return bool(condition)

    tool_versions = {"python": sys.version.split()[0]}
    # ---- zero-STL source scan ------------------------------------------------
    stl_pattern = re.compile(
        r"std::(?!(?:move|is_void_v)\b)|#include\s*<(?:vector|map|array|string|memory|algorithm|span|optional|"
        r"functional|unordered_map|unordered_set|set|list|deque|thread|mutex|chrono|iostream|sstream|"
        r"fstream|filesystem|regex|variant|any)>")
    source_files = sorted([*LIB_DIR.glob("*.hpp"), *LIB_DIR.glob("*.cpp"), *HERE.glob("*.cpp")])
    violations = []
    for path in source_files:
        text = path.read_text(encoding="utf-8")
        match = stl_pattern.search(text)
        if match:
            violations.append(f"{path.relative_to(ROOT).as_posix()}: {match.group(0)}")
    record(not violations and len(source_files) >= 11,
           f"zero-STL source scan files={len(source_files)} violations={len(violations)}")
    if violations:
        failures.extend(violations)

    # ---- public header include purity ---------------------------------------
    allowed_quoted = set(PUBLIC_HEADERS) | {
        "value/value_types.hpp", "value/variant.hpp", "registry/class_db.hpp",
    }
    bad_header_includes = []
    for header_name in PUBLIC_HEADERS:
        text = (LIB_DIR / header_name).read_text(encoding="utf-8")
        for line in text.splitlines():
            stripped = line.strip()
            if not stripped.startswith("#include"):
                continue
            if stripped in ("#include <foundation.hpp>",):
                continue
            match = re.match(r'#include\s+"([^"]+)"', stripped)
            if match and match.group(1) in allowed_quoted:
                continue
            bad_header_includes.append(f"{header_name}: {stripped}")
    record(not bad_header_includes,
           "public headers include only foundation.hpp, reflection value/schema headers and peer reload headers")
    if bad_header_includes:
        failures.extend(bad_header_includes)

    # ---- tool versions -------------------------------------------------------
    for key, compiler, needle in (("em++", "em++", "emcc"),):
        tool = which_tool(compiler, env)
        code, text, _ = run_logged(logs_dir, f"version_{compiler.replace('+', 'p')}", [tool, "--version"], out, env)
        tool_versions[compiler] = text.splitlines()[0] if text else ""
        record(code == 0 and needle in text.lower(), f"{compiler} available: {tool_versions[compiler]}")
    cmake_found = shutil.which("cmake", path=env.get("PATH"))
    ninja_found = shutil.which("ninja", path=env.get("PATH"))
    cmake = cmake_found or "cmake"
    node = which_tool("node", env)
    emcmake = which_tool("emcmake", env)
    if cmake_found:
        code, text, _ = run_logged(logs_dir, "version_cmake", [cmake, "--version"], out, env)
        tool_versions["cmake"] = text.splitlines()[0] if text else ""
    else:
        tool_versions["cmake"] = "absent (using direct em++ fallback)"
    code, text, _ = run_logged(logs_dir, "version_node", [node, "--version"], out, env)
    tool_versions["node"] = text.strip()
    record(code == 0 and tool_versions["node"].startswith("v"), f"node version: {tool_versions['node']}")

    # ---- standalone header compilation on em++ -------------------------------
    header_dir = out / "header_probes"
    header_dir.mkdir(parents=True, exist_ok=True)
    forbidden_trace = re.compile(
        r"[/\\](windows\.h|vulkan\.h|vulkan_core\.h|gl\.h|GLES\w*|SDL|GLFW)[/\\\s]?", re.IGNORECASE)
    root_norm = str(ROOT).replace("\\", "/")
    allowed_header_roots = (
        "/engine/scripting/reload/", "/engine/reflection/", "/engine/foundation/",
    )
    for compiler in ("em++",):
        tool = which_tool(compiler, env)
        for header_name in PUBLIC_HEADERS:
            probe = header_dir / f"{Path(header_name).stem}_{compiler.replace('+', 'p')}.cpp"
            probe.write_text(f'#include "{header_name}"\nint main() {{ return 0; }}\n', encoding="utf-8")
            code, _, stderr = run_logged(
                logs_dir, f"header_{Path(header_name).stem}_{compiler.replace('+', 'p')}",
                [tool, *FLAGS, "-I", LIB_DIR, "-I", ROOT / "engine/reflection", "-I", ROOT / "engine/foundation",
                 "-H", "-c", probe, "-o", header_dir / f"{probe.stem}.o"], out, env)
            trace = stderr
            leaked = forbidden_trace.search(trace)
            foreign = []
            for line in trace.splitlines():
                cleaned = line.lstrip(". ").replace("\\", "/")
                if cleaned.startswith(root_norm):
                    if not any(marker in cleaned for marker in allowed_header_roots):
                        foreign.append(cleaned)
            ok = code == 0 and leaked is None and not foreign
            if not ok:
                failures.append(
                    f"header {header_name} {compiler}: exit={code} leaked="
                    f"{leaked.group(0) if leaked else None} foreign={foreign}")
            record(ok, f"public header standalone {header_name} with {compiler}")

    # ---- Emscripten WASM build and runs -------------------------------------
    normalised = {}
    summaries = {}
    for abi, compiler, prefix, version_needle in (
            ("wasm", "em++", [emcmake], "emcc"),):
        tool = which_tool(compiler, env)
        code, text, _ = run_logged(logs_dir, f"{abi}_compiler_version", [tool, "--version"], out, env)
        record(code == 0 and version_needle in text.lower(), f"{abi} compiler available")
        build = out / abi
        if cmake_found and ninja_found:
            configure = [*prefix, cmake, "-G", "Ninja", "-S", HERE, "-B", build,
                         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
            code, stdout, stderr = run_logged(logs_dir, f"{abi}_configure", configure, out, env)
            if not record(code == 0, f"{abi} configure exit={code}"):
                failures.append(f"{abi} configure failed: {stderr[-1000:]}")
                continue
            code, stdout, stderr = run_logged(
                logs_dir, f"{abi}_build",
                [cmake, "--build", build, "--target", *TARGETS, "--parallel", "6"], out, env)
            if not record(code == 0, f"{abi} build exit={code}"):
                failures.append(f"{abi} build failed: {(stderr + stdout)[-1600:]}")
                continue
        else:
            ok_direct, err_direct = build_direct_empp(logs_dir, build, env)
            if not record(ok_direct, f"{abi} direct em++ build ok={ok_direct}"):
                failures.append(f"{abi} direct em++ build failed: {err_direct}")
                continue

        links_file = build / "reload" / "reload_links.txt"
        links_text = links_file.read_text(encoding="utf-8").strip() if links_file.is_file() else ""
        record(links_text == "nova_foundation;nova_reflection",
               f"{abi} direct library links = '{links_text}'")
        if links_text != "nova_foundation;nova_reflection":
            failures.append(f"{abi} direct links unexpected: {links_text}")

        commands_path = build / "compile_commands.json"
        if commands_path.is_file():
            commands = strict_json_loads(commands_path.read_text(encoding="utf-8"))
            own_sources = {}
            for item in commands:
                source = Path(item["file"]).resolve()
                if source.is_relative_to(LIB_DIR.resolve()) or source.is_relative_to(HERE.resolve()):
                    own_sources[source.name] = item
            for name, item in sorted(own_sources.items()):
                tokens = item["command"].split()
                missing = [flag for flag in FLAGS if flag not in tokens]
                record(not missing, f"{abi} compile flags {name}" + (f" missing={missing}" if missing else ""))
                if missing:
                    failures.append(f"{abi} compile flags {name} missing {missing}")
            record(len(own_sources) >= 6, f"{abi} compile commands cover reload library + tests ({len(own_sources)})")
        else:
            record(False, f"{abi} compile_commands.json missing")

        llvm_nm = shutil.which("llvm-nm", path=env.get("PATH"))
        if llvm_nm:
            nm_code, nm_text, _ = run_logged(logs_dir, "wasm_symbols",
                                             [llvm_nm, "-C", build / "reload" / "libnova_script_reload.a"], out, env)
            stl_symbol = re.search(r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<",
                                   nm_text)
            record(nm_code == 0 and stl_symbol is None, "wasm archive has no STL container symbols")
            if stl_symbol:
                failures.append(f"wasm STL symbol: {stl_symbol.group(0)}")

        link_maps = {}
        allowed_libs = {"libnova_script_reload.a", "libnova_reflection.a", "libnova_foundation.a"}
        for target in TARGETS:
            map_path = build / f"{target}.map"
            if not map_path.is_file():
                record(False, f"wasm link map missing for {target}")
                continue
            map_text = map_path.read_text(encoding="utf-8", errors="replace")
            libs = sorted(set(re.findall(r"libnova_[A-Za-z0-9_]+\.a", map_text)))
            extra = sorted(set(libs) - allowed_libs)
            forbidden = re.search(r"libnova_(?!(?:script_reload|reflection|foundation)\.a)[A-Za-z0-9_]+\.a",
                                  map_text)
            link_maps[target] = libs
            record(not extra and forbidden is None,
                   f"wasm link map {target} only foundation+reflection+script_reload ({libs})")
            if extra or forbidden is not None:
                failures.append(f"{target} unexpected Nova libraries: {extra}")
        (out / "outputs" / "wasm_link_maps.json").write_text(strict_json_dumps(link_maps, indent=2) + "\n",
                                                            encoding="utf-8")

        normalised[abi] = {}
        for target in TARGETS:
            artifact = build / "bin" / f"{target}.js"
            command = [node, artifact]
            run_code, stdout, stderr = run_logged(logs_dir, f"{abi}_{target}", command, out, env)
            combined = stdout + stderr
            (out / "outputs" / f"{abi}_{target}.txt").write_text(combined, encoding="utf-8", newline="\n")
            if not record(run_code == 0, f"{abi} {target} run exit={run_code}"):
                failures.append(f"{abi} {target} failed: {combined[-1400:]}")
            norm_first = normalize(combined)
            normalised[abi][target] = norm_first

            rep_code, rep_out, rep_err = run_logged(logs_dir, f"{abi}_{target}_repeat", command, out, env)
            det_ok = rep_code == 0 and norm_first == normalize(rep_out + rep_err)
            record(det_ok, f"{abi} {target} deterministic repeat output")
            if not det_ok:
                failures.append(f"{abi} {target} non-deterministic repeat output")

            wasm_path = build / "bin" / f"{target}.wasm"
            imports_code, imports_out, _ = run_logged(
                logs_dir, f"{abi}_{target}_wasm_imports",
                [node, "-e", WASM_IMPORTS_SCRIPT, wasm_path], out, env)
            modules = []
            try:
                imports = strict_json_loads(imports_out)
                modules = sorted(set(item.get("module", "") for item in imports))
            except (json.JSONDecodeError, ValueError, TypeError):
                modules = []
            (out / "outputs" / f"{abi}_{target}.wasm_imports.json").write_text(
                strict_json_dumps(modules, indent=None) + "\n", encoding="utf-8")
            allowed_modules = {"env", "wasi_snapshot_preview1"}
            record(imports_code == 0 and bool(modules) and set(modules) <= allowed_modules,
                   f"{abi} {target} wasm imports restricted to env/wasi ({modules})")
            if imports_code != 0 or not set(modules) <= allowed_modules:
                failures.append(f"{abi} wasm imports unexpected {target}: {modules}")

        tests_output = normalised[abi].get("nova_reload_tests", "")
        summary = parse_summary(tests_output)
        summaries[abi] = summary
        record(summary is not None and summary["groups"] == 5 and summary["checks"] > 0 and
               summary["failures"] == 0 and summary["leaks"] == 0,
               f"{abi} test summary={summary}")
        if summary is None:
            failures.append(f"{abi} missing NOVA_RELOAD_TESTS summary")
        for marker in EXPECTED_GROUPS:
            record(marker in tests_output.splitlines(), f"{abi} test marker: {marker[:72]}")
            if marker not in tests_output.splitlines():
                failures.append(f"{abi} missing marker: {marker}")
        purity_output = normalised[abi].get("nova_reload_purity_probe", "")
        record(purity_output == "NOVA_RELOAD_PURITY ok", f"{abi} purity probe marker")
        if purity_output != "NOVA_RELOAD_PURITY ok":
            failures.append(f"{abi} purity output unexpected: {purity_output}")

    # ---- repository gates ----------------------------------------------------
    docs_text = ""
    ran_count = 0
    if not args.skip_repo_checks:
        python = sys.executable
        code, stdout, stderr = run_logged(logs_dir, "check_docs", [python, "-B", "scripts/check_docs.py"], ROOT, env,
                                          timeout=600)
        docs_text = (stdout + stderr).strip()
        record(code == 0 and docs_text.startswith("OK "),
               f"python scripts/check_docs.py exit={code} ({docs_text.splitlines()[-1] if docs_text else ''})")
        if code != 0:
            failures.append(f"check_docs failed: {docs_text[-800:]}")
        code, stdout, stderr = run_logged(
            logs_dir, "scripts_unittest",
            [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"], ROOT, env, timeout=600)
        unit_text = (stdout + stderr).strip()
        ran_match = re.search(r"Ran (\d+) tests?", unit_text)
        ran_count = int(ran_match.group(1)) if ran_match else 0
        unit_lines = unit_text.rstrip().splitlines()
        unit_last = unit_lines[-1].strip() if unit_lines else ""
        unit_ok = (code == 0 and ran_match is not None and ran_count > 0 and
                   (unit_last == "OK" or unit_last.startswith("OK (")))
        record(unit_ok,
               f"python -B -m unittest discover -s scripts exit={code} ({ran_count}/{ran_count})")
        if not unit_ok:
            failures.append(f"scripts unittest failed: {unit_text[-800:]}")

    after = snapshot_sources()
    record(before == after, "engine/scripting/reload + tests/reload source hashes unchanged by verification")
    if before != after:
        failures.append("source tree changed during verification")

    all_ok = not failures and all(item["ok"] for item in checks)
    summary = {
        "result": "PASS" if all_ok else "FAIL",
        "task": "TASK-005-03",
        "output": str(out),
        "checks_total": len(checks),
        "checks_passed": sum(1 for item in checks if item["ok"]),
        "failures": failures,
        "test_summary": summaries,
        "wasm_imports": "env + wasi_snapshot_preview1",
        "direct_links": "nova_foundation;nova_reflection",
        "tools": tool_versions,
        "docs": docs_text.splitlines()[-1] if docs_text else "",
        "scripts_unittest": f"{ran_count}/{ran_count}",
        "group_lines": EXPECTED_GROUPS,
        "checks": checks,
        "gaps": [
            "Reload/library runs against the native-backed IReloadProgram VM abstraction; live daScript JIT/interpreter program swap is not exercised in this task.",
            "engine/scripting/scripting.hpp ScriptGroup is single-group/state-block based and was read for contract alignment; nova_script_reload links only foundation+reflection and does not modify existing scripting sources.",
        ],
    }
    summary_text = strict_json_dumps(summary, indent=2) + "\n"
    strict_json_loads(summary_text)
    (out / "verification_summary.json").write_text(summary_text, encoding="utf-8", newline="\n")
    print("----")
    print(f"checks={summary['checks_passed']}/{summary['checks_total']} failures={len(failures)}")
    print(f"summary={out / 'verification_summary.json'}")
    for failure in failures:
        print(f"FAILURE {failure}")
    print("RESULT " + summary["result"])
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
