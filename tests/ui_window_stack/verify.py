"""Isolated Emscripten WASM32 (Release + ASan + UBSan) verification for tests/ui_window_stack/.

Verifies:
  1. Pure Foundation public header boundary (0 RmlUi / 0 STL leakage) via -H standalone compile.
  2. Locked RmlUi 6.1 pruning audit (0 FreeType, 0 LunaSVG, 0 rlottie).
  3. 4-layer commercial UI window stack (HUD -> Inventory -> ItemDetail -> ConfirmDialog),
     Overlay/Modal/Exclusive layering, middle-layer close, deterministic focus stack restore &
     destroyed-node safe fallback, modal anti-penetration (pointer/key/back), press capture
     cancellation, atomic hot locale/style refresh & rollback with real nova_localization,
     and 50-round 0-doc / 0-geometry / 0-heap leak soak.
  4. Emscripten wasm32 Release, Emscripten wasm32 ASan, Emscripten wasm32 UBSan
     with 100% bit-for-bit cross-profile parity (ADR-0021: Native Windows MinGW retired).
"""

from __future__ import annotations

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

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
UI_DIR = REPO_ROOT / "engine" / "ui"
DEFAULT_OUT_DIR = Path(tempfile.gettempdir()) / "nova-ui-window-stack-verify"
DEFAULT_RMLUI_DIR = Path(os.environ.get("RMLUI_SOURCE_DIR", "")) if os.environ.get("RMLUI_SOURCE_DIR") else (
    Path.home() / ".nova_toolchains" / "deps" / "rmlui-58c75153"
)
DEFAULT_TOOLCHAIN_ROOT = (
    Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", ""))
    if os.environ.get("NOVA_TOOLCHAIN_ROOT")
    else (Path.home() / ".nova_toolchains")
)

OWN_FLAGS = [
    "-std=c++20",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-exceptions",
    "-fno-rtti",
    "-ffp-contract=off",
]

FORBIDDEN_HEADER_RE = re.compile(
    r"(?:[/\\]|^)(?:RmlUi[/\\]|(?:bits/stl_(?:vector|map|tree|algo|list|deque|set|function|queue|stack)\.h|"
    r"bits/basic_string\.h|vector|string|string_view|map|unordered_map|"
    r"unordered_set|set|list|deque|memory|algorithm|functional|optional|variant|span|iostream|"
    r"sstream|fstream|regex|filesystem)(?:[\r\n]|$))",
    re.I | re.M,
)

BANNED_STL_INCLUDE_RE = re.compile(
    r"#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|unordered_set|set|list|deque|"
    r"memory|algorithm|functional|optional|variant|span|iostream|sstream|fstream|regex|filesystem)\s*>",
    re.I,
)

FORBIDDEN_LINK_PATTERNS = (
    (r"\bFT_Init_FreeType\b", "FreeType init symbol"),
    (r"\bFT_New_Face\b|\bFT_Load_Glyph\b|\bFT_Done_FreeType\b", "FreeType API symbol"),
    (r"(?i)libfreetype|freetype\.(?:a|lib|dll|so)", "FreeType library"),
    (r"FontEngineInterfaceDefault|FreeTypeInterface", "RmlUi default FreeType engine"),
    (r"(?i)\blunasvg\b|liblunasvg|SVGPlugin", "LunaSVG / SVG plugin"),
    (r"(?i)\brlottie\b|librlottie|LottiePlugin", "rlottie / Lottie plugin"),
)

REQUIRED_CACHE_ENTRIES = {
    "RMLUI_FONT_ENGINE:STRING": "none",
    "RMLUI_SVG_PLUGIN:BOOL": "OFF",
    "RMLUI_LOTTIE_PLUGIN:BOOL": "OFF",
    "RMLUI_THIRDPARTY_CONTAINERS:BOOL": "OFF",
    "BUILD_SHARED_LIBS:BOOL": "OFF",
}

EXPECTED_SUITES = (
    "WSTACK-01",
    "WSTACK-02",
    "WSTACK-03",
    "WSTACK-04",
    "WSTACK-05",
    "WSTACK-06",
    "WSTACK-07",
    "WSTACK-08",
    "WSTACK-09",
    "WSTACK-10",
    "WSTACK-11",
    "WSTACK-12",
    "WSTACK-13",
    "WSTACK-14",
    "WSTACK-15",
    "WSTACK-16",
    "WSTACK-17",
    "WSTACK-18",
    "WSTACK-19",
    "WSTACK-20",
    "WSTACK-21",
    "WSTACK-22",
    "WSTACK-23",
    "WSTACK-24",
    "WSTACK-25",
)

PERF_METRIC_RE = re.compile(r"^PERF_METRIC\s+(.*)$", re.M)

SUMMARY_RE = re.compile(
    r"^UI_WINDOW_STACK_TESTS suites=(\d+)/(\d+) checks=(\d+) failures=(\d+) "
    r"allocs=(\d+)/(\d+) leaks=(\d+) overall_fp=([0-9a-f]{16})$",
    re.M,
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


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
            raise ValueError(f"output dir must be out-of-repo ({root}): {resolved}")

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


def seed_isolated_em_cache(em_cache: Path, toolchain_root: Path) -> None:
    """Seed our isolated EM_CACHE from prebuilt toolchain sysroot libs to avoid slow cold rebuilds & lock contention."""
    marker = em_cache / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a"
    if marker.is_file():
        return
    candidates = [
        toolchain_root / "emsdk" / "install" / "emscripten" / "cache",
        Path("C:/Program Files/dotnet/packs/Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64/10.0.14/tools/emscripten/cache"),
    ]
    src_cache: Path | None = None
    for cand in candidates:
        if (cand / "sysroot" / "lib" / "wasm32-emscripten" / "libc.a").is_file():
            src_cache = cand
            break
    if src_cache is None:
        return
    if em_cache.exists():
        shutil.rmtree(em_cache)
    em_cache.mkdir(parents=True, exist_ok=True)
    for name in ("sanity.txt", "sysroot_install.stamp"):
        src_file = src_cache / name
        if src_file.is_file():
            shutil.copy2(src_file, em_cache / name)
    for dirname in ("sysroot", "symbol_lists"):
        src_dir = src_cache / dirname
        if src_dir.is_dir():
            shutil.copytree(src_dir, em_cache / dirname, dirs_exist_ok=True)


def build_toolchain_env(out_dir: Path, toolchain_root: Path) -> dict[str, str]:
    env_em_cache = os.environ.get("EM_CACHE", "").strip()
    if env_em_cache:
        em_cache = Path(env_em_cache).resolve()
        require(not em_cache.is_relative_to(REPO_ROOT), f"EM_CACHE must be out-of-repo: {em_cache}")
    else:
        em_cache = out_dir / "em_cache"
    em_cache.mkdir(parents=True, exist_ok=True)
    seed_isolated_em_cache(em_cache, toolchain_root)

    env = dict(os.environ)
    env["TEMP"] = str(out_dir)
    env["TMP"] = str(out_dir)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["NOVA_TOOLCHAIN_ROOT"] = str(toolchain_root)
    env["EM_CACHE"] = str(em_cache)

    em_cfg = toolchain_root / "emsdk" / ".emscripten"
    if em_cfg.is_file():
        env["EM_CONFIG"] = str(em_cfg)

    extra_paths: list[str] = []
    for rel in (
        toolchain_root / "emsdk" / "install" / "emscripten",
        toolchain_root / "emsdk" / "install" / "bin",
        toolchain_root / "bin",
        toolchain_root,
        Path(sys.executable).resolve().parent / "Lib" / "site-packages" / "cmake" / "data" / "bin",
    ):
        if rel.is_dir():
            extra_paths.append(str(rel))

    existing_path = env.get("PATH") or env.get("Path") or ""
    if extra_paths:
        env["PATH"] = os.pathsep.join([*extra_paths, existing_path])
    return env


def resolve_tool(name: str, env: dict[str, str]) -> list[str]:
    exe = shutil.which(name, path=env.get("PATH")) or name
    if exe.lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", exe]
    return [exe]


def run_cmd(
    out_dir: Path,
    log_name: str,
    args: list[str],
    env: dict[str, str],
    cwd: Path | None = None,
    timeout: int = 360,
) -> str:
    cmd = _validate_cmd([*resolve_tool(str(args[0]), env), *[str(a) for a in args[1:]]])
    valid_timeout = _validate_timeout(timeout)
    run_env = dict(env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    proc = subprocess.run(
        cmd,
        cwd=cwd or out_dir,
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


def audit_cmake_cache(cache_path: Path) -> None:
    entries: dict[str, str] = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        key, val = line.split("=", 1)
        entries[key.strip()] = val.strip()
    for key, expected in REQUIRED_CACHE_ENTRIES.items():
        actual = entries.get(key)
        require(actual == expected, f"{cache_path}: expected {key}={expected!r}, got {actual!r}")


def audit_forbidden_symbols(text: str, label: str) -> None:
    require(bool(text.strip()), f"{label}: empty audit input")
    for pattern, desc in FORBIDDEN_LINK_PATTERNS:
        m = re.search(pattern, text)
        if m is not None:
            raise RuntimeError(f"{label}: forbidden {desc} matched ({m.group(0)!r})")


def audit_source_purity(path: Path, allow_rmlui: bool) -> None:
    src = path.read_text(encoding="utf-8")
    if not allow_rmlui:
        require(re.search(r"#\s*include\s*[<\"].*RmlUi|\bRml::", src) is None, f"RmlUi leakage in {path}")
    banned = BANNED_STL_INCLUDE_RE.search(src)
    require(banned is None, f"STL header forbidden by ADR-0012 in {path}: {banned}")
    require(re.search(r"\busing\s+namespace\s+std\b", src) is None, f"using namespace std in {path}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT_DIR)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    parser.add_argument(
        "--toolchain-root",
        type=Path,
        default=Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT))),
    )
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    rmlui_dir = args.rmlui_dir.resolve()
    toolchain_root = args.toolchain_root.resolve()
    require((rmlui_dir / "CMakeLists.txt").is_file(), f"missing locked RmlUi dir: {rmlui_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out_dir):
        parser.error(f"--output must not be a symlink or NTFS junction: {out_dir}")

    env = build_toolchain_env(out_dir, toolchain_root)

    # Static ADR-0012 & public header purity audits.
    ws_hdr = UI_DIR / "window_stack" / "ui_window_stack.hpp"
    ws_cpp = UI_DIR / "window_stack" / "ui_window_stack.cpp"
    ws_bridge = UI_DIR / "internal" / "ui_window_stack_bridge.hpp"
    test_src = HERE / "test_ui_window_stack.cpp"
    c16_hdr = HERE / "c16_suites.hpp"
    wp09_hdr = HERE / "wp09_suites.hpp"
    c15_hdr = HERE / "c15_components_suites.hpp"
    ui_dom_hdr = UI_DIR / "ui_dom.hpp"
    rmlui_dm_cpp = UI_DIR / "rmlui_data_model.cpp"
    audit_source_purity(ws_hdr, allow_rmlui=False)
    audit_source_purity(ui_dom_hdr, allow_rmlui=False)
    audit_source_purity(test_src, allow_rmlui=False)
    audit_source_purity(c16_hdr, allow_rmlui=False)
    audit_source_purity(wp09_hdr, allow_rmlui=False)
    audit_source_purity(c15_hdr, allow_rmlui=False)
    audit_source_purity(ws_cpp, allow_rmlui=True)
    audit_source_purity(rmlui_dm_cpp, allow_rmlui=True)
    audit_source_purity(ws_bridge, allow_rmlui=True)

    node_ver = run_cmd(out_dir, "node_version", ["node", "--version"], env)

    engine_includes = [
        f"-I{REPO_ROOT / 'engine' / p}"
        for p in (
            "ui",
            "ui/window_stack",
            "localization",
            "foundation",
            "scene",
            "camera/2d",
            "rendering",
            "rendering/rhi",
            "rendering/core",
            "rendering/renderer_2d",
            "kernel/core",
            "kernel/jobs",
            "platform/core",
        )
    ]

    # Standalone header & consumer include-closure audit (-H) without RmlUi include path!
    for abi, compiler in (("wasm", "em++"),):
        print(f"=== [{abi}] Checking public header & test zero-STL/zero-RmlUi include closure (-H) ===", flush=True)
        audit_dir = out_dir / f"header_audit_{abi}"
        audit_dir.mkdir(parents=True, exist_ok=True)

        probe_hdr_cpp = audit_dir / "ui_window_stack_standalone.cpp"
        probe_hdr_cpp.write_text('#include "ui_window_stack.hpp"\n', encoding="utf-8")
        for label, src_file in (("public_header", probe_hdr_cpp), ("test_driver", test_src)):
            trace = run_cmd(
                out_dir,
                f"{abi}_closure_{label}",
                [
                    compiler,
                    *OWN_FLAGS,
                    *engine_includes,
                    "-H",
                    "-c",
                    str(src_file),
                    "-o",
                    str(audit_dir / f"{label}.o"),
                ],
                env,
            )
            require(
                FORBIDDEN_HEADER_RE.search(trace) is None,
                f"{abi} {label} leaked forbidden RmlUi/STL header:\n{trace}",
            )

    targets = (
        ("wasm", ""),
        ("wasm_asan", "address"),
        ("wasm_ubsan", "undefined"),
    )

    report: dict = {
        "slice": "tests/ui_window_stack",
        "rmluiDir": str(rmlui_dir),
        "toolchainRoot": str(toolchain_root),
        "emCache": env["EM_CACHE"],
        "nodeVersion": node_ver,
        "targets": {},
    }

    outputs: dict[str, str] = {}
    parsed_summaries: dict[str, dict] = {}

    for target_name, sanitizer in targets:
        comp_ver = run_cmd(out_dir, f"{target_name}_compiler_version", ["em++", "--version"], env)
        print(f"=== [{target_name}] Configuring & building nova_ui_window_stack_tests ===", flush=True)
        build_dir = out_dir / target_name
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
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        ]
        if sanitizer:
            cfg_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")
        run_cmd(out_dir, f"{target_name}_configure", cfg_cmd, env)
        run_cmd(
            out_dir,
            f"{target_name}_build",
            ["cmake", "--build", str(build_dir), "--target", "nova_ui_window_stack_tests", "--parallel", "6"],
            env,
            timeout=1800,
        )

        # Audit CMakeCache, compile_commands, link map, and RmlUi static library for zero FreeType / SVG / Lottie.
        audit_cmake_cache(build_dir / "CMakeCache.txt")
        compile_db_path = build_dir / "compile_commands.json"
        require(compile_db_path.is_file(), f"missing compile_commands.json: {compile_db_path}")
        compile_db = strict_json_loads(compile_db_path.read_text(encoding="utf-8"))
        require(isinstance(compile_db, list) and len(compile_db) > 0, f"{target_name}: empty compile_commands.json")
        map_path = build_dir / "nova_ui_window_stack_tests.map"
        require(map_path.is_file(), f"missing link map: {map_path}")
        map_text = map_path.read_text(encoding="utf-8", errors="replace")
        audit_forbidden_symbols(map_text, f"{target_name}:nova_ui_window_stack_tests.map")

        rml_libs = sorted(build_dir.rglob("librmlui*.a"))
        require(bool(rml_libs), f"{target_name}: could not locate librmlui*.a")
        nm_text = run_cmd(out_dir, f"{target_name}_rmlui_nm", ["emnm", "--defined-only", str(rml_libs[0])], env)
        audit_forbidden_symbols(nm_text, f"{target_name}:{rml_libs[0].name}")

        exe_path = build_dir / "nova_ui_window_stack_tests.js"
        require(exe_path.is_file(), f"missing test binary: {exe_path}")
        test_out = run_cmd(out_dir, f"{target_name}_run", ["node", str(exe_path)], env)
        print(f"--- [{target_name}] output ---\n{test_out}", flush=True)

        require("AddressSanitizer" not in test_out, f"{target_name}: ASan runtime error detected")
        require("LeakSanitizer" not in test_out, f"{target_name}: LSan runtime error detected")
        require("runtime error:" not in test_out, f"{target_name}: UBSan runtime error detected")

        for suite in EXPECTED_SUITES:
            require(f"PASS {suite} " in test_out, f"{target_name}: missing PASS line for {suite}")

        m = SUMMARY_RE.search(test_out)
        require(m is not None, f"{target_name}: missing UI_WINDOW_STACK_TESTS summary line")
        passed_suites, total_suites = int(m.group(1)), int(m.group(2))
        checks, failures = int(m.group(3)), int(m.group(4))
        allocs, deallocs, leaks = int(m.group(5)), int(m.group(6)), int(m.group(7))
        overall_fp = m.group(8)

        expected_count = len(EXPECTED_SUITES)
        require(
            passed_suites == expected_count and total_suites == expected_count,
            f"{target_name}: suites {passed_suites}/{total_suites}",
        )
        require(failures == 0, f"{target_name}: failures={failures}")
        require(leaks == 0 and allocs == deallocs and allocs > 0, f"{target_name}: allocs={allocs}/{deallocs} leaks={leaks}")

        perf_metrics: dict[str, float | int] = {}
        pm = PERF_METRIC_RE.search(test_out)
        require(pm is not None, f"{target_name}: missing PERF_METRIC line")
        for kv in pm.group(1).split():
            if "=" in kv:
                k, v = kv.split("=", 1)
                if "." in v:
                    num = float(v)
                    require(math.isfinite(num), f"{target_name}: non-finite perf metric {k}={v!r}")
                    perf_metrics[k] = num
                else:
                    perf_metrics[k] = int(v)
        require(
            perf_metrics.get("stack_bytes") == 65536,
            f"{target_name}: expected default 64 KiB WASM stack (65536), got {perf_metrics.get('stack_bytes')}",
        )

        # Strip non-deterministic wall-clock PERF_METRIC lines when comparing cross-profile parity.
        norm_out = "\n".join(line for line in test_out.splitlines() if not line.startswith("PERF_METRIC "))
        outputs[target_name] = norm_out
        parsed_summaries[target_name] = {
            "suites": f"{passed_suites}/{total_suites}",
            "checks": checks,
            "failures": failures,
            "allocs": allocs,
            "deallocs": deallocs,
            "leaks": leaks,
            "overallFingerprint": overall_fp,
            "stackBytes": perf_metrics.get("stack_bytes"),
            "perfMetrics": perf_metrics,
        }
        report["targets"][target_name] = {
            "compilerVersion": comp_ver.splitlines()[0],
            "sanitizer": sanitizer or "none",
            "mapBytes": map_path.stat().st_size,
            "rmluiLib": rml_libs[0].name,
            "rmluiSymbolLines": len(nm_text.splitlines()),
            "binaryBytes": exe_path.stat().st_size,
            **parsed_summaries[target_name],
            "outputLines": test_out.splitlines(),
        }

    # Verify 100% bit-for-bit identical normalized output across WASM Release, WASM ASan, and WASM UBSan!
    base_out = outputs["wasm"]
    for other in ("wasm_asan", "wasm_ubsan"):
        require(outputs[other] == base_out, f"Cross-profile output/fingerprint mismatch: wasm vs {other}")
    report["crossTargetParity"] = True

    report_text = strict_json_dumps(report, ensure_ascii=False) + "\n"
    strict_json_loads(report_text)
    (out_dir / "verify_report.json").write_text(report_text, encoding="utf-8", newline="\n")
    base_sum = parsed_summaries["wasm"]
    print(
        f"ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) suites={base_sum['suites']} "
        f"checks={base_sum['checks']} failures=0 allocs={base_sum['allocs']}/{base_sum['deallocs']} leaks=0 "
        f"overall_fp={base_sum['overallFingerprint']} parity=100%"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
