#!/usr/bin/env python3
"""SPEC-009 SUST-01 verification driver (ADR-0021 Emscripten WASM32 closure):
Container migration k-th failure rollback, allocator ownership, iterator/borrow
invalidation, and LIVE Emscripten WASM32 ASan + UBSan + LSan sanitizer verification.

Per ADR-0021, Native Windows x64 ASan/UBSan and MinGW/MSVC host runtime gates are
retired; Web (Emscripten WASM32) ASan/UBSan/LSan is the formal memory-safety gate.

Run from GameEngine root with Python 3.11+:
    python -B tests/sust01_container_san/verify.py --output D:/nova-tmp/sust01
"""
from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import hashlib
import json
import math
import re
import shutil
import stat
import subprocess
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-sust01-container-san"
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")
DOTNET_EMSDK_BASE = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
DOTNET_EMSDK_CACHE = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
DOTNET_EMSDK_PYTHON = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")

OWN_SOURCES = [
    HERE / "sust01_support.hpp",
    HERE / "sust01_san_probe.cpp",
    HERE / "sust01_container_tests.cpp",
]

TEST_COMPILE_SOURCES = [
    ROOT / "engine/foundation/nova_foundation.cpp",
    ROOT / "engine/scene/world/entity.cpp",
    HERE / "sust01_container_tests.cpp",
]

PROBE_COMPILE_SOURCES = [
    ROOT / "engine/foundation/nova_foundation.cpp",
    HERE / "sust01_san_probe.cpp",
]

INCLUDE_FLAGS = [
    f"-I{ROOT / 'engine/foundation'}",
    f"-I{ROOT / 'engine/scene'}",
    f"-I{HERE}",
]

BASE_CXX_FLAGS = [
    "-std=c++20",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-exceptions",
    "-fno-rtti",
]

WASM_LINK_FLAGS = [
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
]

SUITE_PREFIXES = [
    "SUITE_ARR_MOVEONLY_ROLLBACK",
    "SUITE_ARR_COPY_GATE",
    "SUITE_SMALLVEC_ROLLBACK",
    "SUITE_HASHMAP_ROLLBACK_ALIAS",
    "SUITE_QUEUE_SNAPSHOT_ROLLBACK",
    "SUITE_STRING_ALIAS_OOM",
    "SUITE_ALLOCATOR_OWNERSHIP",
    "SUITE_ITERATOR_BORROW_POOL",
]

HEX16_RE = re.compile(r"^[0-9a-f]{16}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")

STL_VIOLATION_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|launder|numeric_limits|"
    r"void_t|true_type|false_type|bool_constant|conditional_t|enable_if_t|"
    r"is_copy_constructible_v|is_copy_assignable_v|is_move_constructible_v|"
    r"is_nothrow_move_constructible_v|is_nothrow_move_assignable_v|is_nothrow_destructible_v|"
    r"is_trivially_copyable_v|is_convertible_v)\b)|"
    r"#\s*include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|functional|optional|variant|iostream|sstream|fstream|random|"
    r"deque|list|queue|stack|thread|mutex|condition_variable|chrono|regex|"
    r"bitset|iterator|numeric|tuple|format|filesystem|any|expected|valarray|ratio|typeindex)>",
    re.M,
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _decode_output(raw: bytes | str | None) -> str:
    if raw is None:
        return ""
    if isinstance(raw, str):
        return raw
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("gbk", errors="replace")


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
        if os.name == "nt":
            st = os.lstat(path)
            attrs = getattr(st, "st_file_attributes", 0)
            if attrs & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400):
                return True
    except OSError:
        return False
    return False


def _has_invalid_path_chars(raw_str: str) -> bool:
    if any(ord(ch) < 32 or ord(ch) == 127 or 0xD800 <= ord(ch) <= 0xDFFF for ch in raw_str):
        return True
    if os.name == "nt":
        # Reject NTFS Alternate Data Stream colons outside drive prefix (e.g. C:\...).
        tail = raw_str[2:] if len(raw_str) >= 2 and raw_str[1] == ":" and raw_str[0].isalpha() else raw_str
        if ":" in tail:
            return True
    return False


def parse_strict_json(raw: str, label: str = "json") -> object:
    require(not raw.startswith("\ufeff"), f"{label}: UTF-8 BOM is not allowed")
    require("\x00" not in raw, f"{label}: NUL byte is not allowed")

    def _reject_constant(token: str) -> object:
        raise ValueError(f"{label}: non-standard JSON constant {token!r}")

    def _reject_dup_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError(f"{label}: duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    def _parse_finite_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"{label}: non-finite float {token!r}")
        return val

    try:
        return json.loads(
            raw,
            parse_constant=_reject_constant,
            parse_float=_parse_finite_float,
            object_pairs_hook=_reject_dup_keys,
        )
    except ValueError as exc:
        raise RuntimeError(f"{label}: invalid strict JSON: {exc}") from exc


def validate_out_of_repo_dir(raw_path: Path, label: str, *, reject_existing_file: bool = True) -> Path:
    raw_str = str(raw_path).strip()
    require(raw_str != "", f"{label} must not be empty")
    require(not _has_invalid_path_chars(raw_str), f"{label} contains forbidden control/ADS characters: {raw_path!r}")
    candidate = Path(os.path.abspath(os.path.normpath(raw_str)))
    # Reject symlinks or NTFS junctions on the target or any existing ancestor.
    for anc in (candidate, *candidate.parents):
        require(not _is_reparse_point(anc), f"{label} must not be or traverse a symlink/junction: {anc}")
    if reject_existing_file and candidate.exists():
        require(candidate.is_dir(), f"{label} must be a directory, not a file: {candidate}")
    resolved = candidate.resolve()
    root_resolved = ROOT.resolve()
    temp_root = Path(tempfile.gettempdir()).resolve()
    require(not resolved.is_relative_to(root_resolved), f"{label} must be outside the GameEngine repository: {resolved}")
    require(not root_resolved.is_relative_to(resolved), f"{label} must not be equal to or an ancestor of the repository: {resolved}")
    require(resolved != resolved.parent, f"{label} must not be a filesystem root: {resolved}")
    require(resolved != temp_root, f"{label} must be a dedicated subdirectory, not the shared temp root: {resolved}")
    return resolved


def run_cmd(
    cmd: list[str],
    env: dict[str, str],
    log_path: Path,
    cwd: Path,
    timeout: int = 240,
) -> tuple[int, str, float]:
    require(len(cmd) > 0 and all(isinstance(part, str) and part != "" for part in cmd), f"invalid command argv: {cmd!r}")
    require(
        isinstance(timeout, (int, float)) and not isinstance(timeout, bool) and math.isfinite(timeout) and timeout > 0,
        f"timeout must be a positive finite number, got {timeout!r}",
    )
    actual_cmd = list(cmd)
    if os.name == "nt" and actual_cmd[0].lower().endswith((".bat", ".cmd")):
        actual_cmd = ["cmd", "/d", "/c", *actual_cmd]
    child_env = dict(env)
    child_env["PYTHONDONTWRITEBYTECODE"] = "1"
    t0 = time.monotonic()
    try:
        proc = subprocess.run(
            actual_cmd,
            cwd=str(cwd),
            env=child_env,
            shell=False,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as exc:
        elapsed = time.monotonic() - t0
        partial = _decode_output(exc.stdout)
        log_path.write_text(
            f"$ {' '.join(actual_cmd)}\ncwd={cwd}\nexit=TIMEOUT\ntimeout_s={timeout}\nelapsed_s={elapsed:.3f}\n\n{partial}",
            encoding="utf-8",
        )
        raise RuntimeError(f"Command timed out after {timeout}s (see {log_path}): {' '.join(actual_cmd)}") from exc
    elapsed = time.monotonic() - t0
    text = _decode_output(proc.stdout)
    log_path.write_text(
        f"$ {' '.join(actual_cmd)}\ncwd={cwd}\nexit={proc.returncode}\nelapsed_s={elapsed:.3f}\n\n{text}",
        encoding="utf-8",
    )
    return proc.returncode, text, elapsed


def seed_em_cache(em_cache: Path, tc_root: Path, inherited_cache: str = "") -> None:
    # Preserve the SDK fingerprint verbatim. Emscripten validates it and invalidates incompatible caches.
    marker = em_cache / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a"
    if not marker.is_file():
        candidates = [
            tc_root / "emsdk" / "install" / "emscripten" / "cache",
            tc_root / "emsdk" / "upstream" / "emscripten" / "cache",
            DOTNET_EMSDK_CACHE,
        ]
        if inherited_cache:
            candidates.insert(0, Path(inherited_cache))
        src_cache = next(
            (c for c in candidates if (c / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file()),
            None,
        )
        if src_cache is not None and src_cache.resolve() != em_cache.resolve():
            em_cache.mkdir(parents=True, exist_ok=True)
            for name in ("sanity.txt", "sysroot_install.stamp"):
                src_file = src_cache / name
                if src_file.is_file():
                    shutil.copy2(src_file, em_cache / name)
            for dirname in ("sysroot", "symbol_lists"):
                src_dir = src_cache / dirname
                if src_dir.is_dir():
                    shutil.copytree(src_dir, em_cache / dirname, dirs_exist_ok=True)


def _is_writable_dir(path: Path) -> bool:
    try:
        path.mkdir(parents=True, exist_ok=True)
        probe = path / ".nova_write_probe"
        probe.write_text("ok", encoding="ascii")
        probe.unlink(missing_ok=True)
        return True
    except OSError:
        return False


def _format_emconfig_raw_path(path: Path, label: str) -> str:
    text = str(path)
    require(
        text != ""
        and "'" not in text
        and '"' not in text
        and not text.endswith("\\")
        and not any(ord(ch) < 32 or ord(ch) == 127 for ch in text),
        f"{label} contains characters unsafe for Emscripten config raw string: {text!r}",
    )
    return f"r'{text}'"


def resolve_toolchain(out: Path) -> tuple[dict[str, str], dict[str, str]]:
    tc_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    env = dict(os.environ)
    # Keep TEMP short (system temp root) to avoid Windows MAX_PATH when Emscripten builds musl ASan libs.
    sys_temp = tempfile.gettempdir()
    env["TEMP"] = sys_temp
    env["TMP"] = sys_temp
    env["TMPDIR"] = sys_temp
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    # ASan/UBSan builds compile sanitizer sysroot archives on demand and require a writable cache.
    env.pop("EM_FROZEN_CACHE", None)
    inherited_cache = os.environ.get("EM_CACHE", "").strip()
    if inherited_cache and _is_writable_dir(Path(inherited_cache)):
        em_cache = validate_out_of_repo_dir(Path(inherited_cache), "EM_CACHE", reject_existing_file=True)
    else:
        em_cache = out / "em_cache"
    em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)

    prepend_paths: list[str] = []
    emxx_path: Path | None = None

    tc_emsdk = tc_root / "emsdk"
    for rel_em, rel_bin in (
        ("install/emscripten/em++.bat", "install/bin"),
        ("upstream/emscripten/em++.bat", "upstream/bin"),
        ("install/emscripten/em++", "install/bin"),
        ("upstream/emscripten/em++", "upstream/bin"),
    ):
        cand = tc_emsdk / rel_em
        if cand.is_file():
            prepend_paths.append(str(cand.parent))
            prepend_paths.append(str(tc_emsdk / rel_bin))
            emxx_path = cand
            tc_em_cfg = tc_emsdk / ".emscripten"
            if tc_em_cfg.is_file():
                env["EM_CONFIG"] = str(tc_em_cfg)
            break

    if prepend_paths:
        env["PATH"] = os.pathsep.join(prepend_paths) + os.pathsep + env.get("PATH", "")

    if emxx_path is None:
        found = shutil.which("em++.bat", path=env.get("PATH")) or shutil.which("em++", path=env.get("PATH"))
        if found is None and (DOTNET_EMSDK_BASE / "emscripten" / "em++.bat").is_file():
            prepend_paths = [str(DOTNET_EMSDK_BASE / "emscripten"), str(DOTNET_EMSDK_BASE / "bin")]
            env["PATH"] = os.pathsep.join(prepend_paths) + os.pathsep + env.get("PATH", "")
            found = str(DOTNET_EMSDK_BASE / "emscripten" / "em++.bat")
            if not env.get("EMSDK_PYTHON") and DOTNET_EMSDK_PYTHON.is_file():
                env["EMSDK_PYTHON"] = str(DOTNET_EMSDK_PYTHON)
        require(found is not None, "Emscripten em++ not found")
        emxx_path = Path(found)

    node_found = shutil.which("node", path=env.get("PATH"))
    require(node_found is not None, "node not found")

    llvm_root = emxx_path.resolve().parent.parent / "bin"
    if not llvm_root.is_dir():
        llvm_root = DOTNET_EMSDK_BASE / "bin"
    seed_em_cache(em_cache, tc_root, inherited_cache)

    # If EM_CONFIG points to a frozen config or is missing for dotnet Emscripten, write an unfrozen config.
    em_cfg_val = env.get("EM_CONFIG", "").strip()
    need_unfrozen_cfg = False
    if em_cfg_val and Path(em_cfg_val).is_file():
        cfg_text = Path(em_cfg_val).read_text(encoding="utf-8", errors="replace")
        if "FROZEN_CACHE" in cfg_text:
            need_unfrozen_cfg = True
    elif not em_cfg_val and (DOTNET_EMSDK_BASE / "bin").is_dir():
        need_unfrozen_cfg = True
    if need_unfrozen_cfg:
        em_cfg_path = out / "emconfig_san.py"
        binaryen_root = emxx_path.resolve().parent.parent
        em_cfg_path.write_text(
            f"LLVM_ROOT = {_format_emconfig_raw_path(llvm_root, 'LLVM_ROOT')}\n"
            f"BINARYEN_ROOT = {_format_emconfig_raw_path(binaryen_root, 'BINARYEN_ROOT')}\n"
            f"NODE_JS = {_format_emconfig_raw_path(Path(node_found), 'NODE_JS')}\n"
            f"CACHE = {_format_emconfig_raw_path(em_cache, 'CACHE')}\n",
            encoding="utf-8",
        )
        env["EM_CONFIG"] = str(em_cfg_path)

    tools = {
        "toolchain_root": str(tc_root),
        "em++": str(emxx_path),
        "node": str(Path(node_found)),
        "em_cache": str(em_cache),
        "em_config": env.get("EM_CONFIG", ""),
    }
    return env, tools


def check_stl_purity() -> dict:
    # Negative self-test: ensure banned STL headers and std:: symbols are always caught.
    for sample in ("#include <vector>\n", "#include <tuple>\n", "std::string s;\n", "std::sort(a, b);\n", "std::unique_ptr<int> p;\n"):
        require(STL_VIOLATION_RE.search(sample) is not None, f"STL purity scanner negative self-test failed on {sample!r}")

    checked = []
    for p in OWN_SOURCES:
        require(p.is_file(), f"Missing SUST-01 source file: {p}")
        text = p.read_text(encoding="utf-8")
        hit = STL_VIOLATION_RE.search(text)
        require(hit is None, f"ADR-0012 STL violation in {p.name}: {hit.group(0) if hit else ''}")
        checked.append({"file": p.relative_to(ROOT).as_posix(), "sha256": sha256_file(p)})
    return {"files": checked, "violations": 0}


def parse_kv(line: str) -> dict[str, str]:
    tokens = line.strip().split()
    require(len(tokens) >= 2, f"Malformed key-value line (missing fields): {line!r}")
    out: dict[str, str] = {}
    for tok in tokens[1:]:
        require("=" in tok, f"Malformed token {tok!r} in line: {line!r}")
        k, v = tok.split("=", 1)
        require(k != "" and v != "", f"Empty key or value in token {tok!r}: {line!r}")
        require(k not in out, f"Duplicate key {k!r} in line: {line!r}")
        out[k] = v
    return out


def _parse_nonneg_int(kv: dict[str, str], key: str, label: str) -> int:
    require(key in kv, f"[{label}] missing required field {key!r}: {kv}")
    val_str = kv[key]
    require(val_str.isdigit(), f"[{label}] expected non-negative integer for {key!r}, got {val_str!r}")
    return int(val_str)


def parse_suite_output(text: str, config_name: str) -> dict:
    lines = [ln.strip() for ln in text.replace("\r", "").splitlines() if ln.strip()]
    fail_lines = [ln for ln in lines if ln.startswith("FAIL ")]
    require(not fail_lines, f"[{config_name}] assertion failure lines detected:\n" + "\n".join(fail_lines[:8]))

    suites: dict[str, dict[str, str]] = {}
    normalized: list[str] = []
    sum_suite_checks = 0
    for pref in SUITE_PREFIXES:
        matches = [ln for ln in lines if ln.startswith(pref + " ")]
        require(len(matches) == 1, f"[{config_name}] expected exactly 1 {pref} line, found {len(matches)}:\n{text}")
        line = matches[0]
        kv = parse_kv(line)
        cases = _parse_nonneg_int(kv, "cases", f"{config_name}/{pref}")
        checks = _parse_nonneg_int(kv, "checks", f"{config_name}/{pref}")
        failures = _parse_nonneg_int(kv, "failures", f"{config_name}/{pref}")
        suite_hash = kv.get("hash", "")
        require(cases >= 1, f"[{config_name}] invalid cases count in {pref}: {line}")
        require(checks >= 1, f"[{config_name}] invalid checks count in {pref}: {line}")
        require(failures == 0, f"[{config_name}] failure in {pref}: {line}")
        require(HEX16_RE.fullmatch(suite_hash) is not None, f"[{config_name}] invalid hash in {pref}: {line}")
        sum_suite_checks += checks
        suites[pref] = kv
        normalized.append(line)

    alloc_matches = [ln for ln in lines if ln.startswith("ALLOC_DETAIL ")]
    pass_matches = [ln for ln in lines if ln.startswith("SUST01_CONTAINER_SAN_PASS ")]
    require(len(alloc_matches) == 1 and len(pass_matches) == 1, f"[{config_name}] expected unique summary lines:\n{text}")
    alloc_line = alloc_matches[0]
    pass_line = pass_matches[0]
    normalized.append(alloc_line)
    normalized.append(pass_line)

    alloc_kv = parse_kv(alloc_line)
    pass_kv = parse_kv(pass_line)
    pass_suites = _parse_nonneg_int(pass_kv, "suites", f"{config_name}/summary")
    pass_checks = _parse_nonneg_int(pass_kv, "checks", f"{config_name}/summary")
    pass_failures = _parse_nonneg_int(pass_kv, "failures", f"{config_name}/summary")
    pass_balanced = _parse_nonneg_int(pass_kv, "alloc_balanced", f"{config_name}/summary")
    overall_hash = pass_kv.get("overall_hash", "")
    require(pass_suites == len(SUITE_PREFIXES), f"[{config_name}] suite count mismatch: {pass_kv}")
    require(pass_checks == sum_suite_checks and pass_checks > 0, f"[{config_name}] check sum mismatch: {pass_checks} != {sum_suite_checks}")
    require(pass_failures == 0, f"[{config_name}] non-zero failures: {pass_kv}")
    require(pass_balanced == 1, f"[{config_name}] unbalanced allocs: {alloc_kv}")
    require(HEX16_RE.fullmatch(overall_hash) is not None, f"[{config_name}] invalid overall_hash: {pass_kv}")

    total_allocs = _parse_nonneg_int(alloc_kv, "total_allocs", f"{config_name}/alloc")
    total_frees = _parse_nonneg_int(alloc_kv, "total_frees", f"{config_name}/alloc")
    active_count = _parse_nonneg_int(alloc_kv, "active_count", f"{config_name}/alloc")
    active_bytes = _parse_nonneg_int(alloc_kv, "active_bytes", f"{config_name}/alloc")
    invalid_deallocs = _parse_nonneg_int(alloc_kv, "invalid_deallocs", f"{config_name}/alloc")
    unexpected_cross = _parse_nonneg_int(alloc_kv, "unexpected_cross", f"{config_name}/alloc")
    align_violations = _parse_nonneg_int(alloc_kv, "align_violations", f"{config_name}/alloc")
    require(
        active_count == 0
        and active_bytes == 0
        and invalid_deallocs == 0
        and unexpected_cross == 0
        and align_violations == 0
        and total_allocs == total_frees
        and total_allocs > 0,
        f"[{config_name}] leak or allocator violation: {alloc_kv}",
    )
    return {
        "suites": suites,
        "alloc": alloc_kv,
        "summary": pass_kv,
        "normalized": normalized,
    }


def validate_summary_json(summary_path: Path, expected_targets: list[str]) -> dict:
    raw = summary_path.read_text(encoding="utf-8")
    parsed = parse_strict_json(raw, str(summary_path.name))
    require(isinstance(parsed, dict), "summary.json root must be a JSON object")
    require(parsed.get("result") == "PASS", f"summary.json result != PASS: {parsed.get('result')!r}")
    require(parsed.get("adr") == "ADR-0021", f"summary.json adr mismatch: {parsed.get('adr')!r}")
    require(parsed.get("blockers") == [], f"summary.json has blockers: {parsed.get('blockers')!r}")
    for key in ("wasm32_asan_status", "wasm32_lsan_status", "wasm32_ubsan_status"):
        require(parsed.get(key) == "LIVE", f"summary.json {key} != LIVE")
    stl = parsed.get("zero_stl", {})
    require(stl.get("violations") == 0 and len(stl.get("files", [])) == len(OWN_SOURCES), "summary.json zero_stl mismatch")
    base_checks = parsed.get("baseline_checks")
    base_hash = parsed.get("baseline_overall_hash", "")
    require(isinstance(base_checks, int) and base_checks > 0, f"summary.json invalid baseline_checks: {base_checks!r}")
    require(isinstance(base_hash, str) and HEX16_RE.fullmatch(base_hash) is not None, f"summary.json invalid baseline_overall_hash: {base_hash!r}")
    runs = parsed.get("runs", {})
    require(isinstance(runs, dict) and list(runs.keys()) == expected_targets, f"summary.json targets mismatch: {list(runs.keys())}")
    for target in expected_targets:
        entry = runs[target]
        require(entry.get("checks") == base_checks, f"summary.json checks mismatch for {target}")
        require(entry.get("overall_hash") == base_hash, f"summary.json hash mismatch for {target}")
        require(isinstance(entry.get("artifact_bytes"), int) and entry["artifact_bytes"] > 0, f"summary.json invalid artifact_bytes for {target}")
        require(HEX64_RE.fullmatch(str(entry.get("artifact_sha256", ""))) is not None, f"summary.json invalid sha256 for {target}")
    return parsed


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="SPEC-009 SUST-01 Emscripten WASM container & sanitizer verification",
        allow_abbrev=False,
    )
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args(argv)

    out = validate_out_of_repo_dir(args.output, "--output", reject_existing_file=True)
    if out.exists():
        shutil.rmtree(out)
    logs = out / "logs"
    bins = out / "bin"
    for d in (logs, bins):
        d.mkdir(parents=True, exist_ok=True)

    stl_report = check_stl_purity()
    print(f"[STL] ADR-0012 zero-STL purity OK ({len(stl_report['files'])} files, 0 violations)", flush=True)

    env, tools = resolve_toolchain(out)
    versions: dict[str, str] = {}
    for label, exe_key in (("em++", "em++"), ("node", "node")):
        rc, txt, _ = run_cmd([tools[exe_key], "--version"], env, logs / f"ver_{label}.log", out, timeout=60)
        require(rc == 0, f"{label} --version failed")
        versions[label] = next((ln.strip() for ln in txt.splitlines() if ln.strip()), "")
        require(versions[label] != "", f"{label} --version produced empty output")

    emxx = tools["em++"]
    node = tools["node"]

    # =========================================================================
    # 1. Emscripten WASM32 Sanitizer LIVE Negative Probes (ASan + LSan + UBSan)
    # =========================================================================
    wasm_probes: dict[str, dict] = {}
    asan_probe_js = bins / "probe_wasm32_asan.js"
    for san_name, san_flag, defect_cases in (
        (
            "wasm32_asan",
            "-fsanitize=address",
            [
                ("asan_hbo", "ERROR: AddressSanitizer: heap-buffer-overflow"),
                ("asan_uaf", "ERROR: AddressSanitizer: heap-use-after-free"),
                ("asan_nova_uaf", "ERROR: AddressSanitizer: heap-use-after-free"),
            ],
        ),
        (
            "wasm32_ubsan",
            "-fsanitize=undefined",
            [
                ("ub_overflow", "runtime error: signed integer overflow"),
                ("ub_shift", "runtime error: shift exponent"),
                ("ub_null", "runtime error: load of null pointer"),
            ],
        ),
    ):
        probe_js = bins / f"probe_{san_name}.js"
        rc_b, txt_b, t_b = run_cmd(
            [
                emxx,
                *BASE_CXX_FLAGS,
                "-O1",
                "-g",
                san_flag,
                "-fno-sanitize-recover=all",
                "-Wno-limited-postlink-optimizations",
                *INCLUDE_FLAGS,
                *[str(p) for p in PROBE_COMPILE_SOURCES],
                *WASM_LINK_FLAGS,
                "-o",
                str(probe_js),
            ],
            env,
            logs / f"probe_{san_name}_build.log",
            out,
            timeout=900,
        )
        require(
            rc_b == 0 and probe_js.is_file() and probe_js.with_suffix(".wasm").is_file(),
            f"Build {san_name} probe failed:\n{txt_b}",
        )
        rc_c, txt_c, _ = run_cmd([node, str(probe_js), "clean"], env, logs / f"probe_{san_name}_clean.log", bins, timeout=60)
        clean_lines = [ln.strip() for ln in txt_c.replace("\r", "").splitlines() if ln.strip()]
        require(
            rc_c == 0
            and clean_lines == ["SUST01_SAN_PROBE mode=clean ok=1 leaks=0"]
            and "AddressSanitizer" not in txt_c
            and "LeakSanitizer" not in txt_c
            and "runtime error:" not in txt_c,
            f"{san_name} clean failed:\n{txt_c}",
        )
        mode_res: dict[str, dict] = {"clean": {"exit": rc_c, "ok": True}}
        for mode_name, expect_diag in defect_cases:
            rc_d, txt_d, _ = run_cmd(
                [node, str(probe_js), mode_name], env, logs / f"probe_{san_name}_{mode_name}.log", bins, timeout=60
            )
            caught = (rc_d != 0) and (expect_diag in txt_d) and ("SUST01_DEFECT_NOT_CAUGHT" not in txt_d)
            require(caught, f"{san_name} FAILED to catch {mode_name}: exit={rc_d}\n{txt_d}")
            matched = next((ln.strip() for ln in txt_d.splitlines() if expect_diag in ln), expect_diag)
            mode_res[mode_name] = {"defect_exit": rc_d, "caught": True, "diagnostic": matched}
        wasm_probes[san_name] = {"status": "LIVE", "compile_s": round(t_b, 3), "modes": mode_res}
        print(f"[PROBE] {san_name}: LIVE ({len(defect_cases)} defect modes caught)", flush=True)

    # 1B. LeakSanitizer (LSan) LIVE negative probe under Emscripten ASan
    rc_lsan, txt_lsan, _ = run_cmd(
        [node, str(asan_probe_js), "lsan_leak"], env, logs / "probe_wasm32_lsan_leak.log", bins, timeout=60
    )
    expect_lsan = "LeakSanitizer: detected memory leaks"
    require(
        rc_lsan != 0
        and "SUST01_SAN_PROBE mode=lsan_leak allocated=128 byte0=90" in txt_lsan
        and expect_lsan in txt_lsan,
        f"wasm32_lsan FAILED to catch intentional leak: exit={rc_lsan}\n{txt_lsan}",
    )
    matched_lsan = next((ln.strip() for ln in txt_lsan.splitlines() if expect_lsan in ln), expect_lsan)
    wasm_probes["wasm32_lsan"] = {
        "status": "LIVE",
        "modes": {
            "lsan_leak": {"defect_exit": rc_lsan, "caught": True, "diagnostic": matched_lsan},
        },
    }
    print(f"[PROBE] wasm32_lsan: LIVE (exit={rc_lsan}, {matched_lsan})", flush=True)

    # =========================================================================
    # 2. Build & Run Full SUST-01 Suite Across Emscripten WASM32 Targets
    # =========================================================================
    configs = [
        {
            "name": "wasm32_release",
            "flags": [*BASE_CXX_FLAGS, "-O2", *WASM_LINK_FLAGS],
            "out": bins / "sust01_wasm32_release.js",
        },
        {
            "name": "wasm32_asan",
            "flags": [
                *BASE_CXX_FLAGS,
                "-O1",
                "-g",
                "-fsanitize=address",
                "-fno-sanitize-recover=all",
                "-Wno-limited-postlink-optimizations",
                *WASM_LINK_FLAGS,
            ],
            "out": bins / "sust01_wasm32_asan.js",
        },
        {
            "name": "wasm32_ubsan",
            "flags": [
                *BASE_CXX_FLAGS,
                "-O1",
                "-g",
                "-fsanitize=undefined",
                "-fno-sanitize-recover=all",
                "-Wno-limited-postlink-optimizations",
                *WASM_LINK_FLAGS,
            ],
            "out": bins / "sust01_wasm32_ubsan.js",
        },
    ]

    runs: dict[str, dict] = {}
    baseline_normalized: list[str] | None = None
    baseline_hash = ""
    baseline_checks = 0

    for cfg in configs:
        name = cfg["name"]
        target_out: Path = cfg["out"]
        rc_b, txt_b, t_b = run_cmd(
            [
                emxx,
                *cfg["flags"],
                *INCLUDE_FLAGS,
                *[str(p) for p in TEST_COMPILE_SOURCES],
                "-o",
                str(target_out),
            ],
            env,
            logs / f"build_{name}.log",
            out,
            timeout=900,
        )
        require(
            rc_b == 0 and target_out.is_file() and target_out.with_suffix(".wasm").is_file(),
            f"Build {name} failed:\n{txt_b}",
        )

        rc_r, txt_r, t_r = run_cmd([node, str(target_out)], env, logs / f"run_{name}.log", bins, timeout=180)
        require(rc_r == 0, f"Run {name} failed (exit={rc_r}):\n{txt_r}")
        require(
            "AddressSanitizer" not in txt_r
            and "LeakSanitizer" not in txt_r
            and "runtime error:" not in txt_r,
            f"Sanitizer error in {name}:\n{txt_r}",
        )

        parsed = parse_suite_output(txt_r, name)
        overall_hash = parsed["summary"]["overall_hash"]
        checks = int(parsed["summary"]["checks"])
        if baseline_normalized is None:
            baseline_normalized = parsed["normalized"]
            baseline_hash = overall_hash
            baseline_checks = checks
        else:
            require(
                parsed["normalized"] == baseline_normalized,
                f"Cross-profile mismatch in {name}:\n{parsed['normalized']}\nvs\n{baseline_normalized}",
            )

        runs[name] = {
            "artifact": target_out.name,
            "artifact_bytes": target_out.stat().st_size,
            "artifact_sha256": sha256_file(target_out),
            "compile_s": round(t_b, 3),
            "run_s": round(t_r, 3),
            "checks": checks,
            "suites": parsed["suites"],
            "alloc": parsed["alloc"],
            "overall_hash": overall_hash,
        }
        print(
            f"[RUN] {name}: checks={checks} failures=0 leaks=0 "
            f"allocs={parsed['alloc']['total_allocs']}/{parsed['alloc']['total_frees']} "
            f"hash={overall_hash} ({t_r:.2f}s)",
            flush=True,
        )

    summary = {
        "result": "PASS",
        "adr": "ADR-0021",
        "wasm32_asan_status": wasm_probes["wasm32_asan"]["status"],
        "wasm32_lsan_status": wasm_probes["wasm32_lsan"]["status"],
        "wasm32_ubsan_status": wasm_probes["wasm32_ubsan"]["status"],
        "blockers": [],
        "tools": tools,
        "versions": versions,
        "zero_stl": stl_report,
        "wasm_probes": wasm_probes,
        "baseline_checks": baseline_checks,
        "baseline_overall_hash": baseline_hash,
        "runs": runs,
    }
    summary_path = out / "summary.json"
    summary_path.write_text(
        json.dumps(summary, indent=2, ensure_ascii=False, allow_nan=False) + "\n",
        encoding="utf-8",
    )
    validate_summary_json(summary_path, [cfg["name"] for cfg in configs])
    print(
        f"RESULT PASS targets={len(runs)} checks={baseline_checks} leaks=0 hash={baseline_hash} "
        f"wasm32_asan=LIVE wasm32_lsan=LIVE wasm32_ubsan=LIVE",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
