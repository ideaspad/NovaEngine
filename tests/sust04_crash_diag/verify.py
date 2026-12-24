"""SPEC-009 SUST-04 verification suite:
- Single-session full-chain diagnostics correlation (buildId/sessionId, CPU/GPU timeline,
  MemoryAccounting + MemoryTagRegistry curve, First-Error FailureCaptureBuffer, full redaction)
- Dev ON vs Dev OFF vs Shipping Compiled-Out vs Shipping Retained microsecond overhead benchmark
  (retaining all raw samples & jitter rounds) + Shipping zero-symbol verification
- Real cross-process controlled crash & deduplicated cold-restart attribution (Emscripten WASM +
  Emscripten ASan/UBSan), including corrupted/truncated/tampered markers and stale-marker replay.

Run from GameEngine root with Python 3.11+:
    python -B tests/sust04_crash_diag/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust04
"""

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path(tempfile.gettempdir()) / "nova_spec009_sust04"
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

TARGETS = ("nova_sust04_session", "nova_sust04_bench", "nova_sust04_crash_proc")
PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

ALLOWED_SYSTEM_HEADERS = {
    "stddef.h",
    "stdint.h",
    "stdlib.h",
    "string.h",
    "stdio.h",
    "math.h",
    "limits.h",
    "time.h",
    "limits",
    "type_traits",
    "utility",
    "initializer_list",
    "atomic",
    "new",
}

FORBIDDEN_STL_HEADERS = set(
    """
    algorithm any array bitset chrono deque execution expected filesystem flat_map flat_set
    format forward_list fstream functional generator hive inplace_vector iomanip ios iosfwd
    iostream istream iterator list map mdspan memory memory_resource numeric optional ostream
    print queue random ranges ratio regex scoped_allocator set span spanstream sstream stack
    stacktrace string string_view strstream syncstream thread tuple typeindex unordered_map
    unordered_set valarray variant vector
    """.split()
)

FORBIDDEN_STD_TOKENS = re.compile(
    r"\bstd::(?:vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|queue|"
    r"stack|array|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple|span|"
    r"sort|stable_sort|find|find_if|copy|fill|transform|accumulate|chrono|cout|cerr|cin|"
    r"stringstream|ostringstream|istringstream|ifstream|ofstream|fstream|filesystem|regex|"
    r"mt19937|random_device)\b"
)

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)

FORBIDDEN_LINK_MAP = re.compile(
    r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script|rhi|vfx|save)\.a\(|"
    r"\b(?:user32|gdi32|vulkan-1|opengl32|glfw|SDL2|RmlUi|daScript)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS_PURE = {
    "abort",
    "_abort_js",
    "exit",
    "proc_exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "emscripten_notify_memory_growth",
    "fd_write",
    "fd_close",
    "fd_seek",
    "clock_time_get",
    "emscripten_get_now",
    "_emscripten_get_now_is_monotonic",
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(str(detail))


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
            raise ValueError(f"Output directory must be outside GameEngine repository ({root}): {resolved}")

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


def _validate_cmd(cmd: list[str]) -> list[str]:
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess command argument: {item!r}")
    return cmd


def _parse_finite_float(raw: str, label: str) -> float:
    val = float(raw)
    require(math.isfinite(val), f"Non-finite float for {label}: {raw!r}")
    return val


def extract_symbol_lines(nm_output: str) -> list[str]:
    names = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            names.append(m.group(2))
    return names


def _dotnet_emscripten_dirs() -> tuple[Path, Path, Path, Path, Path] | None:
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


def seed_em_cache(out_root: Path, tc_root: Path) -> Path:
    em_cache = out_root / "em_cache"
    stamp = em_cache / "sysroot_install.stamp"
    if not stamp.is_file():
        candidates = []
        seed_raw = os.environ.get("NOVA_EM_CACHE_SEED", "").strip()
        if seed_raw:
            candidates.append(Path(seed_raw))
        orig_cache = os.environ.get("EM_CACHE", "").strip()
        if orig_cache:
            candidates.append(Path(orig_cache))
        candidates.extend([
            tc_root / "emsdk" / "cache",
            tc_root / "emsdk" / "install" / "emscripten" / "cache",
            tc_root / "emsdk" / "upstream" / "emscripten" / "cache",
        ])
        dn = _dotnet_emscripten_dirs()
        if dn is not None and dn[3].is_dir():
            candidates.append(dn[3])
        src = next((p for p in candidates if (p / "sysroot_install.stamp").is_file() or (p / "sysroot").is_dir()), None)
        if src is not None:
            if em_cache.exists():
                shutil.rmtree(em_cache)
            shutil.copytree(src, em_cache, ignore=shutil.ignore_patterns("*.lock", "cache.lock"))
            if not stamp.is_file():
                stamp.write_text("seeded\n", encoding="ascii")
            print(f"[EM_CACHE] seeded isolated EM_CACHE from {src} -> {em_cache}", flush=True)
        else:
            em_cache.mkdir(parents=True, exist_ok=True)
    return em_cache


def build_env(out_root: Path) -> dict:
    tc_raw = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_raw:
        tc_root = Path(tc_raw)
    elif (Path.home() / ".nova_toolchains").is_dir():
        tc_root = Path.home() / ".nova_toolchains"
    else:
        tc_root = DEFAULT_TOOLCHAIN_ROOT
    frozen_in_env = os.environ.get("EM_FROZEN_CACHE", "").strip() == "1"
    em_cache_raw = "" if frozen_in_env else os.environ.get("EM_CACHE", "").strip()
    if em_cache_raw:
        em_cache = Path(em_cache_raw)
        em_cache.mkdir(parents=True, exist_ok=True)
    else:
        em_cache = seed_em_cache(out_root, tc_root)
    env = dict(
        os.environ,
        TEMP=str(out_root),
        TMP=str(out_root),
        EM_CACHE=str(em_cache),
        PYTHONDONTWRITEBYTECODE="1",
    )
    env.pop("EM_FROZEN_CACHE", None)
    em_cfg = tc_root / "emsdk" / ".emscripten"
    if em_cfg.is_file():
        env["EM_CONFIG"] = str(em_cfg)
    tc_candidates = [
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "install" / "bin",
        tc_root / "emsdk" / "upstream" / "emscripten",
        tc_root / "emsdk" / "upstream" / "bin",
        tc_root / "bin",
        tc_root,
    ]
    tc_parts = [str(p) for p in tc_candidates if p.is_dir()]
    existing_entries = [
        p for p in env.get("PATH", "").split(os.pathsep)
        if p and not p.strip(' "').upper().startswith("F:")
    ]
    seen = set()
    deduped = []
    for entry in [*tc_parts, *existing_entries]:
        key = os.path.normcase(os.path.normpath(entry))
        if key not in seen:
            seen.add(key)
            deduped.append(entry)
    env["PATH"] = os.pathsep.join(deduped)
    dn = _dotnet_emscripten_dirs()
    if dn is not None and not env.get("EMSDK_PYTHON") and dn[4].is_file():
        env["EMSDK_PYTHON"] = str(dn[4])
    if not shutil.which("em++", path=env["PATH"]) and dn is not None:
        tools_dir, em_dir, bin_dir, _cache_pack, _py_pack = dn
        env["PATH"] = os.pathsep.join([str(em_dir), str(bin_dir), env["PATH"]])
    existing_cfg = env.get("EM_CONFIG", "").strip()
    if existing_cfg and Path(existing_cfg).is_file():
        if frozen_in_env:
            cfg_lines = [
                ln for ln in Path(existing_cfg).read_text(encoding="utf-8", errors="replace").splitlines()
                if not re.match(r"^\s*(?:CACHE|FROZEN_CACHE)\s*=", ln)
            ]
            cfg_lines.append(f"CACHE = r'{em_cache}'")
            cfg_lines.append("FROZEN_CACHE = False")
            cfg_path = out_root / "emconfig.py"
            cfg_path.write_text("\n".join(cfg_lines) + "\n", encoding="utf-8", newline="\n")
            env["EM_CONFIG"] = str(cfg_path)
    elif dn is not None:
        tools_dir, _em_dir, bin_dir, _cache_pack, _py_pack = dn
        cfg_path = out_root / "emconfig.py"
        node_exe = shutil.which("node", path=env["PATH"]) or r"C:\Program Files\nodejs\node.exe"
        cfg_path.write_text(
            f"LLVM_ROOT = r'{bin_dir}'\n"
            f"BINARYEN_ROOT = r'{tools_dir}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{em_cache}'\n",
            encoding="ascii",
            newline="\n",
        )
        env["EM_CONFIG"] = str(cfg_path)
    return env


def invoke(out_root: Path, log_dir: Path, *args, cwd: Path | None = None, check: bool = True, timeout: int = 300):
    env = build_env(out_root)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    exe = shutil.which(str(args[0]), path=env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    cmd = _validate_cmd(cmd)
    valid_timeout = _validate_timeout(timeout)
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=cwd or log_dir,
        env=env,
        shell=False,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=valid_timeout,
    )
    elapsed = time.monotonic() - t0
    with (log_dir / "commands.log").open("a", encoding="utf-8") as log:
        print(f"> [{elapsed:.2f}s] {subprocess.list2cmdline(cmd)}", file=log)
        print(f"exit={res.returncode}", file=log)
        if res.stdout:
            print("STDOUT:\n" + res.stdout.rstrip()[-4000:], file=log)
        if res.stderr:
            print("STDERR:\n" + res.stderr.rstrip()[-4000:], file=log)
        print("", file=log)
    if check and res.returncode != 0:
        raise RuntimeError(
            f"Command failed (exit {res.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-3000:]}\nSTDERR:\n{res.stderr[-3000:]}"
        )
    return res, elapsed


def strip_comments_and_strings(text: str) -> str:
    out = []
    i = 0
    n = len(text)
    state = "code"
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nxt == "/":
                state = "line_comment"
                out.append("  ")
                i += 2
                continue
            if ch == "/" and nxt == "*":
                state = "block_comment"
                out.append("  ")
                i += 2
                continue
            if ch == '"':
                state = "string"
                out.append(" ")
                i += 1
                continue
            if ch == "'":
                state = "char"
                out.append(" ")
                i += 1
                continue
            out.append(ch)
            i += 1
        elif state == "line_comment":
            if ch == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
        elif state == "block_comment":
            if ch == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
        else:
            if ch == "\\" and i + 1 < n:
                out.append("  ")
                i += 2
                continue
            if (state == "string" and ch == '"') or (state == "char" and ch == "'"):
                state = "code"
                out.append(" ")
                i += 1
                continue
            out.append("\n" if ch == "\n" else " ")
            i += 1
    return "".join(out)


def audit_cpp_text(label: str, raw: str) -> list[str]:
    errors = []
    stripped = strip_comments_and_strings(raw)
    for match in INCLUDE_RE.finditer(raw):
        delim, target = match.group(1), match.group(2)
        line = raw.count("\n", 0, match.start()) + 1
        if delim == "<":
            leaf = target.split("/")[-1].lower()
            if leaf in FORBIDDEN_STL_HEADERS:
                errors.append(f"{label}:{line}: forbidden STL header <{target}>")
            elif target not in ALLOWED_SYSTEM_HEADERS and not target.endswith(".hpp"):
                errors.append(f"{label}:{line}: header <{target}> outside ADR-0012 allowlist")
    for match in FORBIDDEN_STD_TOKENS.finditer(stripped):
        line = stripped.count("\n", 0, match.start()) + 1
        errors.append(f"{label}:{line}: forbidden STL token {match.group(0)}")
    return errors


def run_stl_audit() -> dict:
    neg = audit_cpp_text("synthetic.cpp", "#include <vector>\nstd::string s;\n")
    require(len(neg) >= 2, f"STL negative self-test failed: {neg}")
    files = sorted(p for p in HERE.rglob("*") if p.suffix.lower() in {".hpp", ".h", ".cpp"})
    require(len(files) >= 5, f"Expected >=5 C++ files in {HERE}, got {len(files)}")
    violations = []
    for path in files:
        rel = path.relative_to(REPO_ROOT).as_posix()
        violations.extend(audit_cpp_text(rel, path.read_text(encoding="utf-8-sig")))
    require(not violations, "ADR-0012 STL violations:\n" + "\n".join(violations))
    print(f"[STL] ADR-0012 audit PASS ({len(files)} files clean, negative self-test verified)", flush=True)
    return {"files_checked": [p.relative_to(REPO_ROOT).as_posix() for p in files], "violations": 0}


def run_standalone_header_check(out: Path) -> dict:
    includes = [REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/diagnostics", HERE]
    probe = out / "header_check_sust04_common.cpp"
    probe.write_text('#include "sust04_common.hpp"\n', encoding="ascii")
    results = {}
    for label, compiler in (("wasm32", "em++"),):
        for mode, extra in (("dev", []), ("ship", ["-DNOVA_DIAG_SHIPPING=1"])):
            obj = out / f"header_check_{label}_{mode}.o"
            r, _ = invoke(
                out,
                out,
                compiler,
                "-std=c++20",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fno-exceptions",
                "-fno-rtti",
                "-ffp-contract=off",
                *extra,
                *[f"-I{inc}" for inc in includes],
                "-H",
                "-c",
                probe,
                "-o",
                obj,
            )
            trace = r.stdout + "\n" + r.stderr
            require(
                not re.search(
                    r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|renderer_2d|render_core|scene|camera|scripting|ui|platform)[/\\\s]?",
                    trace,
                    re.I,
                ),
                f"Forbidden transitive header in sust04_common.hpp ({label}/{mode})",
            )
            results[f"{label}_{mode}"] = "PASS"
    print("[HEADER] sust04_common.hpp standalone compile: wasm32 (dev+ship) PASS", flush=True)
    return results


def run_sanitizer_selfcheck(out: Path) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    results = {}

    target = "emscripten_wasm32"
    results[target] = {}
    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        extra = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_out = probe_dir / f"{target}_{mode}_defect.js"
        invoke(
            out,
            probe_dir,
            "em++",
            *PROBE_FLAGS,
            *extra,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_out,
        )

        run_def, _ = invoke(out, probe_dir, "node", defect_out, check=False)
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"Sanitizer probe failed to detect {mode} on {target} (exit={run_def.returncode}):\n{combined}",
        )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            out,
            probe_dir,
            "em++",
            *PROBE_FLAGS,
            *extra,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(out, probe_dir, "node", clean_out, check=True)
        matched = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit_code": run_def.returncode,
            "clean_exit_code": run_clean.returncode,
            "matched_diagnostic": matched,
        }
        print(
            f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_def.returncode}, clean_exit={run_clean.returncode})",
            flush=True,
        )

    leak_out = probe_dir / "emscripten_wasm32_lsan_defect.js"
    invoke(
        out,
        probe_dir,
        "em++",
        *PROBE_FLAGS,
        "-fsanitize=address",
        "-fno-sanitize-recover=all",
        "-g",
        "-Wno-limited-postlink-optimizations",
        "-DNOVA_CHECK_LEAK",
        HERE / "sanitizer_probe.cpp",
        *NODE_FLAGS,
        "-o",
        leak_out,
    )
    run_leak, _ = invoke(out, probe_dir, "node", leak_out, check=False)
    leak_comb = run_leak.stdout + "\n" + run_leak.stderr
    require(
        run_leak.returncode != 0 and "LeakSanitizer: detected memory leaks" in leak_comb,
        f"LSan probe failed on wasm32 (exit={run_leak.returncode}):\n{leak_comb}",
    )
    matched_lsan = next(
        (ln.strip() for ln in leak_comb.splitlines() if "LeakSanitizer: detected memory leaks" in ln),
        "LeakSanitizer: detected memory leaks",
    )
    results[target]["leak"] = {
        "status": "LIVE",
        "defect_exit_code": run_leak.returncode,
        "matched_diagnostic": matched_lsan,
    }
    print(f"[SAN-CHECK] {target} leak (LSan): LIVE (defect_exit={run_leak.returncode})", flush=True)

    (out / "sanitizer_selfcheck.json").write_text(
        strict_json_dumps(results) + "\n", encoding="utf-8", newline="\n"
    )
    return results


def parse_kv(line: str) -> dict:
    kv = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            kv[k] = v
    return kv


def build_profile_direct(out: Path, build_dir: Path, diag_mode: str, sanitizer: str) -> float:
    t0 = time.monotonic()
    inc_foundation = REPO_ROOT / "engine" / "foundation"
    inc_diag = REPO_ROOT / "engine" / "diagnostics"
    obj_dir = build_dir / "obj"
    diag_dir = build_dir / "diagnostics"
    obj_dir.mkdir(parents=True, exist_ok=True)
    diag_dir.mkdir(parents=True, exist_ok=True)

    base_flags = [
        "-std=c++20",
        "-O1" if sanitizer else "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-exceptions",
        "-fno-rtti",
        "-ffp-contract=off",
    ]
    if sanitizer:
        base_flags.extend([
            "-g",
            f"-fsanitize={sanitizer}",
            "-fno-sanitize-recover=all",
            "-Wno-limited-postlink-optimizations",
        ])
    diag_def = "-DNOVA_DIAG_SHIPPING=1" if diag_mode == "SHIPPING" else "-DNOVA_DIAG_PROFILE=1"
    compile_db = []

    def compile_one(src: Path, obj: Path, includes: list[Path], extra_defs: list[str]) -> None:
        obj.parent.mkdir(parents=True, exist_ok=True)
        cmd = ["em++", *base_flags, *extra_defs, *[f"-I{inc}" for inc in includes], "-c", src, "-o", obj]
        invoke(out, build_dir, *cmd)
        compile_db.append({
            "directory": str(build_dir),
            "command": " ".join(str(x) for x in cmd),
            "file": str(src),
        })

    f_obj = obj_dir / "nova_foundation.o"
    compile_one(inc_foundation / "nova_foundation.cpp", f_obj, [inc_foundation], [])
    f_lib = build_dir / "libnova_foundation.a"
    invoke(out, build_dir, "llvm-ar", "rcs", f_lib, f_obj)

    diag_srcs = [
        inc_diag / "diag_profile.cpp",
        inc_diag / "debug_draw.cpp",
        inc_diag / "telemetry.cpp",
        inc_diag / "memory_pressure.cpp",
        inc_diag / "log_crash.cpp",
    ]
    diag_objs = []
    for src in diag_srcs:
        obj = obj_dir / f"diag_{src.stem}.o"
        compile_one(src, obj, [inc_diag, inc_foundation], [diag_def])
        diag_objs.append(obj)
    diag_lib = diag_dir / "libnova_diagnostics.a"
    invoke(out, build_dir, "llvm-ar", "rcs", diag_lib, *diag_objs)

    target_srcs = (
        ("nova_sust04_session", HERE / "sust04_session.cpp"),
        ("nova_sust04_bench", HERE / "sust04_bench.cpp"),
        ("nova_sust04_crash_proc", HERE / "sust04_crash_proc.cpp"),
    )
    for target, src in target_srcs:
        obj = build_dir / "CMakeFiles" / f"{target}.dir" / f"{src.name}.o"
        compile_one(src, obj, [HERE, inc_diag, inc_foundation], [diag_def])
        link_cmd = [
            "em++",
            "-O1" if sanitizer else "-O2",
            obj,
            diag_lib,
            f_lib,
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sALLOW_MEMORY_GROWTH=1",
            f"-Wl,-Map={build_dir / (target + '.map')}",
        ]
        if target == "nova_sust04_crash_proc":
            link_cmd.append("-sNODERAWFS=1")
        if sanitizer:
            link_cmd.extend([
                "-g",
                f"-fsanitize={sanitizer}",
                "-fno-sanitize-recover=all",
                "-Wno-limited-postlink-optimizations",
                "-sINITIAL_MEMORY=67108864",
            ])
        else:
            link_cmd.append("-sSTACK_OVERFLOW_CHECK=2")
        link_cmd.extend(["-o", build_dir / f"{target}.js"])
        invoke(out, build_dir, *link_cmd)

    (build_dir / "compile_commands.json").write_text(
        strict_json_dumps(compile_db) + "\n", encoding="utf-8", newline="\n"
    )
    return time.monotonic() - t0


def build_profile(out: Path, name: str, *, diag_mode: str, sanitizer: str = "") -> dict:
    build_dir = out / f"build_{name}"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)

    env = build_env(out)
    use_cmake = bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))
    if use_cmake:
        cmake_cmd = [
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            HERE,
            "-B",
            build_dir,
            f"-DNOVA_ROOT={REPO_ROOT.as_posix()}",
            f"-DNOVA_DIAG_PROFILE_MODE={diag_mode}",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
        ]
        if sanitizer:
            cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

        _, t_cfg = invoke(out, build_dir, *cmake_cmd)
        _, t_bld = invoke(out, build_dir, "cmake", "--build", build_dir, "--target", *TARGETS, "--parallel", "6")
    else:
        t_cfg = 0.0
        t_bld = build_profile_direct(out, build_dir, diag_mode, sanitizer)

    # Verify strict compile flags on all own translation units.
    expected_flags = [
        "-std=c++20",
        "-O1" if sanitizer else "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
        "-ffp-contract=off",
    ]
    if sanitizer:
        expected_flags.append(f"-fsanitize={sanitizer}")
    commands = strict_json_loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    own_count = 0
    for item in commands:
        src_path = Path(item["file"]).resolve()
        if src_path.is_relative_to(HERE):
            tokens = item["command"].split()
            for flag in expected_flags:
                require(flag in tokens, f"Missing {flag} for {src_path} in {name}")
            own_count += 1
    require(own_count == 3, f"Expected 3 own translation units in {name}, got {own_count}")

    # Symbol purity audit on libnova_diagnostics.a & Shipping targets.
    diag_lib = build_dir / "diagnostics" / "libnova_diagnostics.a"
    require(diag_lib.is_file(), f"Missing {diag_lib}")
    lib_nm, _ = invoke(out, build_dir, "llvm-nm", "-C", diag_lib)
    lib_syms = extract_symbol_lines(lib_nm.stdout)
    require(
        not any(re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s) for s in lib_syms),
        f"Forbidden STL symbol in {diag_lib}",
    )

    shipping_debugdraw_syms = 0
    shipping_scopedcpu_syms = 0
    if diag_mode == "SHIPPING":
        bad_dd = [s for s in lib_syms if re.search(r"DebugDraw", s, re.I)]
        bad_sc = [s for s in lib_syms if re.search(r"ScopedCpuZone", s, re.I)]
        shipping_debugdraw_syms += len(bad_dd)
        shipping_scopedcpu_syms += len(bad_sc)
        require(not bad_dd, f"Shipping {name} lib leaked DebugDraw symbols: {bad_dd}")
        require(not bad_sc, f"Shipping {name} lib leaked ScopedCpuZone symbols: {bad_sc}")
    else:
        require(any("DebugDrawCollector" in s for s in lib_syms), f"{name} lib missing DebugDrawCollector symbols")

    binary_sizes = {}
    for target in TARGETS:
        map_path = build_dir / f"{target}.map"
        require(map_path.is_file(), f"Missing link map: {map_path}")
        map_text = map_path.read_text(encoding="utf-8", errors="replace")
        require(not FORBIDDEN_LINK_MAP.search(map_text), f"Forbidden dependency in {map_path}")

        exe = build_dir / f"{target}.js"
        require(exe.is_file(), f"Missing output binary: {exe}")
        wasm_bin = exe.with_suffix(".wasm")
        binary_sizes[target] = wasm_bin.stat().st_size if wasm_bin.is_file() else exe.stat().st_size

        if diag_mode == "SHIPPING":
            obj_dir = build_dir / "CMakeFiles" / f"{target}.dir"
            for obj in sorted(obj_dir.rglob("*.o")):
                obj_nm, _ = invoke(out, build_dir, "llvm-nm", "-C", obj)
                obj_syms = extract_symbol_lines(obj_nm.stdout)
                bad_dd = sorted(s for s in obj_syms if re.search(r"DebugDraw", s, re.I))
                bad_sc = sorted(s for s in obj_syms if re.search(r"ScopedCpuZone", s, re.I))
                shipping_debugdraw_syms += len(bad_dd)
                shipping_scopedcpu_syms += len(bad_sc)
                require(not bad_dd, f"Shipping {name} {obj} leaked DebugDraw symbols: {bad_dd}")
                require(not bad_sc, f"Shipping {name} {obj} leaked ScopedCpuZone symbols: {bad_sc}")

        if not sanitizer and target != "nova_sust04_crash_proc":
            wasm_file = exe.with_suffix(".wasm")
            script = (
                "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            )
            imp_r, _ = invoke(out, build_dir, "node", "-e", script, wasm_file)
            imports = strict_json_loads(imp_r.stdout)
            require(
                all(item["name"] in ALLOWED_WASM_IMPORTS_PURE for item in imports),
                f"{name}/{target} unexpected wasm imports: {imports}",
            )

    build_sec = round(t_cfg + t_bld, 3)
    print(
        f"[BUILD] {name} ({diag_mode}{'/' + sanitizer if sanitizer else ''}): OK ({build_sec:.2f}s, "
        f"sizes={binary_sizes}, ship_dd_syms={shipping_debugdraw_syms})",
        flush=True,
    )
    return {
        "name": name,
        "dir": build_dir,
        "wasm": True,
        "diag_mode": diag_mode,
        "sanitizer": sanitizer,
        "build_sec": build_sec,
        "binary_sizes": binary_sizes,
        "shipping_debugdraw_syms": shipping_debugdraw_syms,
        "shipping_scopedcpu_syms": shipping_scopedcpu_syms,
    }


def check_no_sanitizer_errors(label: str, res) -> None:
    combined = res.stdout + "\n" + res.stderr
    require(
        "AddressSanitizer" not in combined
        and "LeakSanitizer" not in combined
        and "runtime error:" not in combined,
        f"Sanitizer diagnostic in {label}:\n{combined[-3000:]}",
    )


def run_session_suite(out: Path, run_dir: Path, build_info: dict) -> dict:
    exe = build_info["dir"] / "nova_sust04_session.js"
    cmd = ["node", exe]
    res, elapsed = invoke(out, run_dir, *cmd, check=True)
    check_no_sanitizer_errors(f"{build_info['name']}_session", res)

    line = next((ln.strip() for ln in res.stdout.splitlines() if ln.strip().startswith("SUST04_SESSION ")), None)
    require(line is not None, f"Missing SUST04_SESSION line in {build_info['name']}:\n{res.stdout}")
    kv = parse_kv(line)
    require(kv["failures"] == "0" and kv["leaks"] == "0", f"Session failures/leaks in {build_info['name']}: {kv}")
    if build_info["diag_mode"] == "SHIPPING":
        require(
            kv["draw_eval"] == "0" and kv["trace_eval"] == "0" and kv["debug_assert_eval"] == "0" and kv["verify_eval"] == "1",
            f"Shipping macro purity failed in {build_info['name']}: {kv}",
        )
    else:
        require(
            kv["draw_eval"] == "1" and kv["trace_eval"] == "1" and kv["debug_assert_eval"] == "0" and kv["verify_eval"] == "1",
            f"Dev macro evaluation unexpected in {build_info['name']}: {kv}",
        )
    print(
        f"[SESSION] {build_info['name']}: checks={kv['checks']} failures=0 leaks=0 "
        f"gpu_avail={kv['gpu_avail']} gpu_unavail={kv['gpu_unavail']} "
        f"mem_peak={kv['mem_global_peak']}<sum({kv['mem_sum_peaks']}) "
        f"redacted={kv['redacted_total']} digest={kv['digest']} ({elapsed:.2f}s)",
        flush=True,
    )
    kv["run_sec"] = round(elapsed, 3)
    return kv


def run_bench_suite(out: Path, run_dir: Path, build_info: dict) -> dict:
    exe = build_info["dir"] / "nova_sust04_bench.js"
    cmd = ["node", exe]
    res, elapsed = invoke(out, run_dir, *cmd, check=True)
    check_no_sanitizer_errors(f"{build_info['name']}_bench", res)

    modes = {}
    raw_rounds = {}
    summary = {}
    for raw in res.stdout.replace("\r", "").splitlines():
        ln = raw.strip()
        if ln.startswith("BENCH_MODE "):
            kv = parse_kv(ln)
            require(
                int(kv["samples"]) == int(kv["rounds"]) * int(kv["frames_per_round"]),
                f"{build_info['name']} discarded samples in {kv['mode']}",
            )
            modes[kv["mode"]] = kv
        elif ln.startswith("BENCH_RAW_ROUNDS "):
            kv = parse_kv(ln)
            mode = kv.pop("mode")
            require(len(kv) == 16, f"{build_info['name']} missing raw rounds for {mode}: {len(kv)}")
            raw_rounds[mode] = kv
        elif ln.startswith("SUST04_BENCH "):
            summary = parse_kv(ln)

    require(summary.get("ok") == "1" and summary.get("leaks") == "0", f"Bench failed in {build_info['name']}: {summary}")
    require(len(modes) == 2 and len(raw_rounds) == 2, f"Expected 2 bench modes in {build_info['name']}, got {list(modes)}")
    if build_info["diag_mode"] == "SHIPPING":
        require(
            summary.get("draw_eval") == "0"
            and summary.get("trace_eval") == "0"
            and summary.get("debug_assert_eval") == "0"
            and summary.get("verify_eval") == "1",
            f"Shipping bench macro purity failed: {summary}",
        )

    for mname, mkv in sorted(modes.items()):
        print(
            f"[BENCH] {build_info['name']}/{mname}: p50={mkv['p50_us']}us p95={mkv['p95_us']}us "
            f"p99={mkv['p99_us']}us mean={mkv['mean_us']}us max={mkv['max_us']}us "
            f"outliers_retained={mkv['outliers_retained']} self_bytes={mkv['diag_self_bytes']} "
            f"checksum={mkv['checksum']}",
            flush=True,
        )
    return {"modes": modes, "raw_rounds": raw_rounds, "summary": summary, "run_sec": round(elapsed, 3)}


def parse_crash_proc_line(stdout: str, label: str) -> dict:
    line = next((ln.strip() for ln in stdout.splitlines() if ln.strip().startswith("SUST04_CRASH_PROC ")), None)
    require(line is not None, f"Missing SUST04_CRASH_PROC output in {label}:\n{stdout}")
    return parse_kv(line)


def run_cross_process_scenarios(out: Path, run_dir: Path, build_info: dict) -> dict:
    name = build_info["name"]
    exe = build_info["dir"] / "nova_sust04_crash_proc.js"
    base_cmd = ["node", exe]

    def spawn(step_label: str, state_dir: Path, args: list[str], expect_rc: int):
        res, elapsed = invoke(out, run_dir, *base_cmd, "--state-dir", str(state_dir), *args, check=False)
        require(
            res.returncode == expect_rc,
            f"{name}/{step_label}: expected exit={expect_rc}, got {res.returncode}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}",
        )
        check_no_sanitizer_errors(f"{name}/{step_label}", res)
        kv = parse_crash_proc_line(res.stdout, f"{name}/{step_label}")
        kv["exit_code"] = res.returncode
        kv["run_sec"] = round(elapsed, 3)
        return kv

    scenarios = {}

    # Scenario 1: ConfirmedCrash (Proc 1 exit 77) -> Cold Restart #1 (Proc 2 report=1 & archive)
    #             -> Cold Restart #2 (Proc 3 report=0) -> Stale Marker Replay (Proc 4 dup_suppressed=1, report=0)
    s1_dir = run_dir / f"{name}_s1_confirmed"
    if s1_dir.exists():
        shutil.rmtree(s1_dir)
    s1_dir.mkdir(parents=True, exist_ok=True)

    p1 = spawn("s1_proc1_crash", s1_dir, ["--mode", "crash_confirmed", "--session-id", "1001", "--build-id", "nova-sust04-0.9.0-rc1"], 77)
    require(p1["redacted_clean"] == "1" and p1["first_error"] != "0", f"{name}/s1_p1 mismatch: {p1}")
    expected_first_err = p1["first_error"]
    require((s1_dir / "crash_marker.bin").is_file() and (s1_dir / "failure_summary.txt").is_file(), f"{name}/s1_p1 missing persisted files")

    p2 = spawn("s1_proc2_restart1", s1_dir, ["--mode", "restart_clean", "--session-id", "1002", "--build-id", "nova-sust04-0.9.0-rc1"], 0)
    require(
        p2["outcome"] == "ConfirmedCrash"
        and p2["prev_session_id"] == "1001"
        and p2["prev_build_id"] == "nova-sust04-0.9.0-rc1"
        and p2["prev_first_error"] == expected_first_err
        and p2["prev_last_tick"] == "240"
        and p2["reported_count"] == "1"
        and p2["corrupted"] == "0"
        and p2["dup_suppressed"] == "0"
        and p2["summary_correlated"] == "1"
        and p2["summary_secrets_clean"] == "1"
        and p2["ok"] == "1",
        f"{name}/s1_p2 mismatch: {p2}",
    )
    require((s1_dir / "archive_marker_1001.bin").is_file(), f"{name}/s1_p2 did not archive residual marker")

    p3 = spawn("s1_proc3_restart2", s1_dir, ["--mode", "restart_clean", "--session-id", "1003", "--build-id", "nova-sust04-0.9.0-rc1"], 0)
    require(
        p3["outcome"] == "CleanSession"
        and p3["prev_session_id"] == "1002"
        and p3["reported_count"] == "0"
        and p3["corrupted"] == "0"
        and p3["dup_suppressed"] == "0"
        and p3["ok"] == "1",
        f"{name}/s1_p3 double-report or state mismatch: {p3}",
    )

    # Scenario 4 (Stale Replay): copy archived 1001 marker back onto crash_marker.bin -> MUST NOT double-report!
    shutil.copy2(s1_dir / "archive_marker_1001.bin", s1_dir / "crash_marker.bin")
    p4 = spawn("s4_proc4_stale_replay", s1_dir, ["--mode", "restart_clean", "--session-id", "1004", "--build-id", "nova-sust04-0.9.0-rc1"], 0)
    require(
        p4["outcome"] == "ConfirmedCrash"
        and p4["prev_session_id"] == "1001"
        and p4["reported_count"] == "0"
        and p4["dup_suppressed"] == "1"
        and p4["ok"] == "1",
        f"{name}/s4_p4 stale replay failed deduplication: {p4}",
    )
    scenarios["confirmed_crash_and_replay"] = {"proc1": p1, "proc2": p2, "proc3": p3, "proc4_stale_replay": p4}

    # Scenario 2: UncleanExit (residual active marker ONLY, no MarkConfirmedCrash -> UnknownInterrupt, NEVER ConfirmedCrash/OOM)
    s2_dir = run_dir / f"{name}_s2_unclean"
    if s2_dir.exists():
        shutil.rmtree(s2_dir)
    s2_dir.mkdir(parents=True, exist_ok=True)

    u1 = spawn("s2_proc1_unclean", s2_dir, ["--mode", "crash_unclean", "--session-id", "2001", "--build-id", "nova-sust04-0.9.0-rc1"], 88)
    u2 = spawn("s2_proc2_restart1", s2_dir, ["--mode", "restart_clean", "--session-id", "2002", "--build-id", "nova-sust04-0.9.0-rc1"], 0)
    require(
        u2["outcome"] == "UnknownInterrupt"
        and u2["prev_session_id"] == "2001"
        and u2["reported_count"] == "1"
        and u2["corrupted"] == "0"
        and u2["ok"] == "1",
        f"{name}/s2_u2 mismatch: {u2}",
    )
    u3 = spawn("s2_proc3_restart2", s2_dir, ["--mode", "restart_clean", "--session-id", "2003", "--build-id", "nova-sust04-0.9.0-rc1"], 0)
    require(
        u3["outcome"] == "CleanSession"
        and u3["prev_session_id"] == "2002"
        and u3["reported_count"] == "0"
        and u3["ok"] == "1",
        f"{name}/s2_u3 double-report mismatch: {u3}",
    )
    scenarios["unclean_exit"] = {"proc1": u1, "proc2": u2, "proc3": u3}

    # Scenario 3: Corrupted marker recovery (3a truncated 17B, 3b tampered checksum, 3c empty 0B)
    corrupt_results = {}
    valid_wire = bytearray((s1_dir / "archive_marker_1001.bin").read_bytes())
    require(len(valid_wire) == 106, f"Expected 106-byte wire marker, got {len(valid_wire)}")
    tampered_wire = bytearray(valid_wire)
    tampered_wire[82] ^= 0x01  # Flip confirmedCrashFlag without updating checksum -> integrity failure!
    tampered_wire[80] = 0x01

    for sub_name, payload, sid_base in (
        ("truncated_17b", bytes(valid_wire[:17]), 3100),
        ("tampered_checksum", bytes(tampered_wire), 3200),
        ("empty_0b", b"", 3300),
    ):
        c_dir = run_dir / f"{name}_s3_{sub_name}"
        if c_dir.exists():
            shutil.rmtree(c_dir)
        c_dir.mkdir(parents=True, exist_ok=True)
        (c_dir / "crash_marker.bin").write_bytes(payload)

        c1 = spawn(f"s3_{sub_name}_recover", c_dir, ["--mode", "restart_clean", "--session-id", str(sid_base + 1)], 0)
        require(
            c1["corrupted"] == "1"
            and c1["outcome"] == "UnknownInterrupt"
            and c1["reported_count"] == "1"
            and c1["ok"] == "1",
            f"{name}/s3_{sub_name}_recover mismatch: {c1}",
        )
        c2 = spawn(f"s3_{sub_name}_post_clean", c_dir, ["--mode", "restart_clean", "--session-id", str(sid_base + 2)], 0)
        require(
            c2["corrupted"] == "0"
            and c2["outcome"] == "CleanSession"
            and c2["reported_count"] == "0"
            and c2["ok"] == "1",
            f"{name}/s3_{sub_name}_post_clean mismatch: {c2}",
        )
        corrupt_results[sub_name] = {"recover": c1, "post_clean": c2}

    scenarios["corrupted_markers"] = corrupt_results

    # Scenario 5: Cross-version restart + full 64-bit (>2^53) sessionId attribution + consecutive launch separation
    s5_dir = run_dir / f"{name}_s5_cross_build"
    if s5_dir.exists():
        shutil.rmtree(s5_dir)
    s5_dir.mkdir(parents=True, exist_ok=True)

    sid_v1 = "1152921504606863361"  # 0x1000000000004001 (> 2^53)
    sid_v2_a = "1152921504606863362"
    sid_v2_b = "1152921504606863363"
    cb1 = spawn("s5_v1_crash", s5_dir, ["--mode", "crash_confirmed", "--session-id", sid_v1, "--build-id", "nova-build-v1"], 77)
    cb2 = spawn("s5_v2_restart1", s5_dir, ["--mode", "restart_clean", "--session-id", sid_v2_a, "--build-id", "nova-build-v2"], 0)
    require(
        cb2["outcome"] == "ConfirmedCrash"
        and cb2["integrity"] == "Valid"
        and cb2["prev_build_id"] == "nova-build-v1"
        and cb2["prev_session_id"] == sid_v1
        and cb2["reported_count"] == "1"
        and cb2["summary_correlated"] == "1"
        and cb2["summary_secrets_clean"] == "1"
        and cb2["ok"] == "1",
        f"{name}/s5_v2_restart1 cross-build attribution mismatch: {cb2}",
    )
    cb3 = spawn("s5_v2_restart2", s5_dir, ["--mode", "restart_clean", "--session-id", sid_v2_b, "--build-id", "nova-build-v2"], 0)
    require(
        cb3["outcome"] == "CleanSession"
        and cb3["integrity"] == "Valid"
        and cb3["prev_build_id"] == "nova-build-v2"
        and cb3["prev_session_id"] == sid_v2_a
        and cb3["reported_count"] == "0"
        and cb3["ok"] == "1",
        f"{name}/s5_v2_restart2 consecutive launch mismatch: {cb3}",
    )
    scenarios["cross_build_restart"] = {"v1_crash": cb1, "v2_restart1": cb2, "v2_restart2": cb3}

    # Scenario 6: Invalid identity fail-closed rejection (sessionId==0, buildId > 63B, empty buildId)
    #             + non-NUL-terminated wire buildId[63] != 0 rejected as corrupted.
    s6_dir = run_dir / f"{name}_s6_invalid_id"
    if s6_dir.exists():
        shutil.rmtree(s6_dir)
    s6_dir.mkdir(parents=True, exist_ok=True)
    for bad_label, bad_args in (
        ("zero_session_id", ["--mode", "restart_clean", "--session-id", "0", "--build-id", "nova-valid"]),
        ("oversized_64b_build_id", ["--mode", "restart_clean", "--session-id", "5001", "--build-id", "x" * 64]),
        ("empty_build_id", ["--mode", "restart_clean", "--session-id", "5002", "--build-id", ""]),
    ):
        bad_res, _ = invoke(out, run_dir, *base_cmd, "--state-dir", str(s6_dir), *bad_args, check=False)
        require(
            bad_res.returncode == 2,
            f"{name}/s6_{bad_label}: expected exit=2 fail-closed, got {bad_res.returncode}",
        )
        check_no_sanitizer_errors(f"{name}/s6_{bad_label}", bad_res)

    bad_nul_wire = bytearray(valid_wire)
    bad_nul_wire[16 + 63] = ord("Z")  # non-NUL last byte of buildId[64]
    (s6_dir / "crash_marker.bin").write_bytes(bytes(bad_nul_wire))
    s6_rec = spawn("s6_bad_nul_recover", s6_dir, ["--mode", "restart_clean", "--session-id", "5010", "--build-id", "nova-valid"], 0)
    require(
        s6_rec["corrupted"] == "1"
        and s6_rec["integrity"] == "InvalidBuildId"
        and s6_rec["outcome"] == "UnknownInterrupt"
        and s6_rec["reported_count"] == "1"
        and s6_rec["ok"] == "1",
        f"{name}/s6_bad_nul_recover mismatch: {s6_rec}",
    )
    scenarios["invalid_identity_guards"] = {"bad_nul_recover": s6_rec, "cli_rejects": 3}

    print(
        f"[CRASH-PROC] {name}: S1(ConfirmedCrash 77->report=1->report=0, stale_replay dup_suppressed=1) "
        f"S2(UncleanExit 88->UnknownInterrupt report=1->report=0) "
        f"S3(truncated/tampered/empty safe recovery->report=0) "
        f"S5(cross-build v1->v2 64-bit sid) S6(invalid id/wire fail-closed) PASS",
        flush=True,
    )
    return scenarios


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()

    try:
        out = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")

    # 1. Static zero-STL audit + standalone header compile + tool versions.
    stl_audit = run_stl_audit()
    header_checks = run_standalone_header_check(out)

    env_probe = build_env(out)
    versions = {"python": sys.version.splitlines()[0].strip()}
    for tool in ("em++", "llvm-nm", "cmake", "ninja", "node"):
        if tool in ("cmake", "ninja") and not shutil.which(tool, path=env_probe.get("PATH")):
            versions[tool] = "absent (using direct em++ fallback)"
            continue
        r, _ = invoke(out, out, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    # 2. Sanitizer liveness self-check (Emscripten UBSan + ASan + LSan MUST be LIVE).
    san_check = run_sanitizer_selfcheck(out)
    require(
        san_check["emscripten_wasm32"]["undefined"]["status"] == "LIVE"
        and san_check["emscripten_wasm32"]["address"]["status"] == "LIVE"
        and san_check["emscripten_wasm32"]["leak"]["status"] == "LIVE",
        "Expected Emscripten UBSan, ASan, and LSan to all be LIVE",
    )

    # 3. Build 4 Emscripten WASM profiles: Dev/Ship + Dev UBSan/ASan.
    profile_specs = [
        ("wasm_dev", "DEVELOPMENT", ""),
        ("wasm_ship", "SHIPPING", ""),
        ("wasm_dev_ubsan", "DEVELOPMENT", "undefined"),
        ("wasm_dev_asan", "DEVELOPMENT", "address"),
    ]
    builds = {}
    for pname, dmode, san in profile_specs:
        builds[pname] = build_profile(out, pname, diag_mode=dmode, sanitizer=san)

    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)

    # 4. Run Pillar 1 (Single-Session Full-Chain Correlation) across all 4 profiles & verify exact parity.
    session_results = {}
    for pname, info in builds.items():
        session_results[pname] = run_session_suite(out, run_dir, info)

    dev_digests = sorted({session_results[k]["digest"] for k in ("wasm_dev", "wasm_dev_ubsan", "wasm_dev_asan")})
    ship_digests = sorted({session_results["wasm_ship"]["digest"]})
    require(len(dev_digests) == 1, f"Dev session cross-config digest mismatch: {dev_digests}")
    require(len(ship_digests) == 1, f"Ship session digest missing: {ship_digests}")

    # 5. Run Pillar 2 (Dev ON/OFF vs Shipping Compiled-Out/Retained microsecond overhead) on release builds.
    bench_results = {}
    bench_checksums = set()
    for pname in ("wasm_dev", "wasm_ship"):
        bres = run_bench_suite(out, run_dir, builds[pname])
        bench_results[pname] = bres
        for mkv in bres["modes"].values():
            bench_checksums.add(mkv["checksum"])
    sorted_bench_checksums = sorted(bench_checksums)
    require(len(sorted_bench_checksums) == 1, f"Bench workload checksum mismatch across modes: {sorted_bench_checksums}")

    # Compute exact Dev vs Shipping overhead deltas (microseconds + binary sizes).
    overhead_comparison = {}
    for platform, dev_key, ship_key in (("wasm32", "wasm_dev", "wasm_ship"),):
        dev_on = bench_results[dev_key]["modes"]["dev_diag_on"]
        dev_off = bench_results[dev_key]["modes"]["dev_diag_off"]
        ship_out = bench_results[ship_key]["modes"]["shipping_compiled_out"]
        ship_ret = bench_results[ship_key]["modes"]["shipping_retained_diag"]
        dev_on_p95 = _parse_finite_float(dev_on["p95_us"], f"{dev_key}/dev_diag_on.p95_us")
        dev_off_p95 = _parse_finite_float(dev_off["p95_us"], f"{dev_key}/dev_diag_off.p95_us")
        ship_out_p95 = _parse_finite_float(ship_out["p95_us"], f"{ship_key}/shipping_compiled_out.p95_us")
        ship_ret_p95 = _parse_finite_float(ship_ret["p95_us"], f"{ship_key}/shipping_retained_diag.p95_us")
        overhead_comparison[platform] = {
            "dev_on_p95_us": dev_on_p95,
            "dev_off_p95_us": dev_off_p95,
            "ship_compiled_out_p95_us": ship_out_p95,
            "ship_retained_diag_p95_us": ship_ret_p95,
            "delta_dev_on_minus_dev_off_p95_us": round(dev_on_p95 - dev_off_p95, 3),
            "delta_dev_on_minus_ship_compiled_out_p95_us": round(dev_on_p95 - ship_out_p95, 3),
            "delta_ship_retained_minus_ship_compiled_out_p95_us": round(ship_ret_p95 - ship_out_p95, 3),
            "dev_self_bytes": int(dev_on["diag_self_bytes"]),
            "ship_self_bytes": int(ship_out["diag_self_bytes"]),
            "dev_bench_binary_bytes": builds[dev_key]["binary_sizes"]["nova_sust04_bench"],
            "ship_bench_binary_bytes": builds[ship_key]["binary_sizes"]["nova_sust04_bench"],
            "ship_debugdraw_symbols": builds[ship_key]["shipping_debugdraw_syms"],
            "ship_scopedcpu_symbols": builds[ship_key]["shipping_scopedcpu_syms"],
        }

    # 6. Run Pillar 3 (Real Cross-Process Controlled Crash & Deduplicated Cold-Restart Attribution) across ALL 4 profiles.
    crash_proc_results = {}
    for pname, info in builds.items():
        crash_proc_results[pname] = run_cross_process_scenarios(out, run_dir, info)

    report = {
        "status": "PASS",
        "task": "SPEC-009 SUST-04",
        "em_cache": build_env(out).get("EM_CACHE", str(out / "em_cache")),
        "versions": versions,
        "stl_audit": stl_audit,
        "standalone_headers": header_checks,
        "sanitizer_selfcheck": san_check,
        "builds": {
            k: {
                "diag_mode": v["diag_mode"],
                "sanitizer": v["sanitizer"],
                "build_sec": v["build_sec"],
                "binary_sizes": v["binary_sizes"],
                "shipping_debugdraw_syms": v["shipping_debugdraw_syms"],
                "shipping_scopedcpu_syms": v["shipping_scopedcpu_syms"],
            }
            for k, v in builds.items()
        },
        "session_parity": {
            "dev_digest": dev_digests[0],
            "ship_digest": ship_digests[0],
            "profiles": session_results,
        },
        "bench_workload_checksum": sorted_bench_checksums[0],
        "overhead_comparison": overhead_comparison,
        "bench_profiles": bench_results,
        "cross_process_scenarios": crash_proc_results,
    }
    summary_text = strict_json_dumps(report) + "\n"
    strict_json_loads(summary_text)
    (out / "summary.json").write_text(summary_text, encoding="utf-8", newline="\n")
    print(
        f"PASS sust04_crash_diag profiles={len(builds)} dev_digest={dev_digests[0]} "
        f"ship_digest={ship_digests[0]} bench_checksum={sorted_bench_checksums[0]} "
        f"shipping_debugdraw_syms=0 cross_process_all_4_profiles=PASS",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
