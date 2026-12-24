"""Isolated Emscripten WASM verification for engine/ui (ADR-0021: UI-01..03, GEOM-01..03, FONT-01..06, MODEL-01..04, HUD-01..02)."""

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
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_ui_verify"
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

EXPECTED_UNITS = (
    "UI-01",
    "UI-02",
    "UI-03",
    "GEOM-01",
    "GEOM-02",
    "GEOM-03",
    "FONT-01",
    "FONT-02",
    "FONT-03",
    "FONT-04",
    "FONT-05",
    "FONT-06",
    "MODEL-01",
    "MODEL-02",
    "MODEL-03",
    "MODEL-04",
    "HUD-01",
    "HUD-02",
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
    node_dirs = sorted((emsdk / "node").glob("*/bin")) if (emsdk / "node").exists() else []
    py_dirs = sorted((emsdk / "python").glob("*")) if (emsdk / "python").exists() else []
    paths = [str(TOOLCHAIN_ROOT), str(em_dir), str(em_bin)]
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
            timeout: int = 300) -> str:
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
    entries = {}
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


def default_stack_probe(out_dir: Path) -> Path:
    """Apply only to this standalone test target, leaving the shared CMake project intact."""
    probe = out_dir / "stack_probe.cpp"
    probe.write_text(
        '#include <emscripten/stack.h>\n#include <stdio.h>\n'
        'static void __attribute__((constructor)) ReportStack() {\n'
        '    printf("C15_STACK bytes=%u\\n", static_cast<unsigned>(\n'
        '        emscripten_stack_get_base() - emscripten_stack_get_end()));\n'
        '}\n', encoding="utf-8")
    hook = out_dir / "default_stack.cmake"
    hook.write_text(
        'function(nova_ui_verify_default_stack)\n'
        '    get_target_property(opts nova_ui_tests LINK_OPTIONS)\n'
        '    list(FILTER opts EXCLUDE REGEX "^-sSTACK_SIZE=")\n'
        '    if(NOT "-sSTACK_OVERFLOW_CHECK=2" IN_LIST opts)\n'
        '        message(FATAL_ERROR "Stack overflow checks must be enabled")\n'
        '    endif()\n'
        '    set_property(TARGET nova_ui_tests PROPERTY LINK_OPTIONS "${opts}")\n'
        '    target_sources(nova_ui_tests PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/stack_probe.cpp")\n'
        '    target_compile_definitions(nova_ui_tests PRIVATE NOVA_UI_VERIFY_LOCALE=1)\n'
        '    set(loc "${CMAKE_CURRENT_SOURCE_DIR}/../localization")\n'
        '    target_sources(nova_ui_tests PRIVATE "${loc}/locale_id.cpp" "${loc}/message_format.cpp"\n'
        '        "${loc}/string_table.cpp" "${loc}/localization_server.cpp")\n'
        'endfunction()\n'
        'cmake_language(DEFER CALL nova_ui_verify_default_stack)\n', encoding="utf-8")
    return hook


def summarize_costs(test_out: str, out_dir: Path) -> None:
    for name in ('C15-ATLAS', 'C15-LOCALE', 'C15-SERVER'):
        require(f'PASS {name} ' in test_out, f'missing {name} pass')
    require("PASS C15-COST cells=500 frames_per_case=20" in test_out, "missing C15-COST pass")
    require("C15_RESIDENCY oldCells=500 candidateCells=500" in test_out, "missing double layout peak")
    scenarios = ("idle", "aba", "single", "locale", "scroll")
    metrics = ("dirty updates layouts compiles requests hits transformB copyB atlasB textureB geometryB allocs "
               "inFlight evicted writesNs updateNs submitNs").split()
    rows = {scenario: [] for scenario in scenarios}
    for line in test_out.splitlines():
        if not line.startswith("C15_COST "):
            continue
        record = dict(pair.split("=", 1) for pair in line.split()[1:])
        scenario = record.pop("scenario")
        frame = int(record.pop("frame"))
        require(scenario in rows and frame == len(rows[scenario]), f"unexpected frame: {line}")
        require(set(record) >= set(metrics), f"incomplete cost counters: {line}")
        rows[scenario].append({key: int(value) for key, value in record.items()})

    summary = {}
    table = ["scenario metric sum p50 p95 max slowest_or_peak_frame"]
    for scenario, frames in rows.items():
        require(len(frames) == 20, f"missing cost frames for {scenario}")
        summary[scenario] = {}
        for metric in sorted(frames[0]):
            values = [frame[metric] for frame in frames]
            ordered = sorted(values)
            # Nearest rank on 20 measurements. Peak indices are zero-based.
            stats = dict(total=sum(values), p50=ordered[9], p95=ordered[18],
                         max=ordered[-1], peakFrame=values.index(ordered[-1]))
            summary[scenario][metric] = stats
            table.append(f"{scenario} {metric} " + " ".join(map(str, stats.values())))
    costs_text = strict_json_dumps(summary) + "\n"
    strict_json_loads(costs_text)
    (out_dir / "costs.json").write_text(costs_text, encoding="utf-8", newline="\n")
    (out_dir / "costs.txt").write_text("\n".join(table) + "\n", encoding="utf-8", newline="\n")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, REPO_ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    rmlui_dir = args.rmlui_dir.resolve()
    require((rmlui_dir / "CMakeLists.txt").is_file(), f"missing locked RmlUi dir: {rmlui_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out_dir):
        parser.error(f"--output must not be a symlink or NTFS junction: {out_dir}")

    env = build_wasm_env(out_dir)

    # 1. Verify locked RmlUi checkout has ZERO vendor patches.
    rml_status = run_cmd(out_dir, "rmlui_git_status", ["git", "-C", str(rmlui_dir), "status", "--short"], env)
    require(rml_status == "", f"locked RmlUi checkout is dirty: {rml_status!r}")
    rml_commit = run_cmd(out_dir, "rmlui_git_rev", ["git", "-C", str(rmlui_dir), "rev-parse", "HEAD"], env)
    require(rml_commit == "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad", f"unexpected RmlUi commit: {rml_commit}")

    node_ver = run_cmd(out_dir, "node_version", ["node", "--version"], env)
    require(node_ver.startswith("v"), f"unexpected Node version: {node_ver}")

    public_headers = sorted(UI_DIR.glob("*.hpp"))
    require([h.name for h in public_headers] == ["glyph_atlas.hpp", "ui.hpp", "ui_dom.hpp", "ui_system.hpp"],
            f"unexpected public headers: {[h.name for h in public_headers]}")

    # Static source guard on public headers & test consumer: zero RmlUi includes or symbols, zero Win32 GDI.
    for path in [*public_headers, HERE / "test_ui.cpp", *sorted(HERE.glob("c15_*.hpp"))]:
        src = path.read_text(encoding="utf-8")
        require(re.search(r"#\s*include\s*[<\"].*RmlUi|\bRml::", src) is None, f"RmlUi leakage in {path}")
    for hdr in public_headers:
        src = hdr.read_text(encoding="utf-8")
        require(re.search(r"\bWin32GlyphRasterizer\b|\bWin32Gdi\b|\bNOVA_UI_WIN32_GDI\b", src) is None,
                f"Win32 GDI reference leaked in public header {hdr}")

    engine_includes = [
        f"-I{REPO_ROOT / 'engine' / p}"
        for p in (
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

    report = {
        "rmluiCommit": rml_commit,
        "rmluiDirty": False,
        "nodeVersion": node_ver,
        "publicHeaders": [h.name for h in public_headers],
        "platformMatrix": "wasm32-emscripten",
        "targets": {},
    }

    abi = "wasm"
    compiler = "em++"
    print(f"=== [{abi}] Checking compiler & standalone public headers ===", flush=True)
    comp_ver = run_cmd(out_dir, f"{abi}_compiler_version", [compiler, "--version"], env)
    require("3.1." in comp_ver, f"{abi} compiler mismatch: {comp_ver}")

    # Standalone compile every public engine/ui/*.hpp WITHOUT RmlUi include path!
    header_dir = out_dir / f"headers_{abi}"
    header_dir.mkdir(parents=True, exist_ok=True)
    for hdr in public_headers:
        probe_cpp = header_dir / f"{hdr.stem}_standalone.cpp"
        probe_cpp.write_text(f'#include "{hdr.name}"\n', encoding="utf-8")
        trace = run_cmd(
            out_dir,
            f"{abi}_header_{hdr.stem}",
            [compiler, *OWN_FLAGS, *engine_includes, "-fsyntax-only", "-H", str(probe_cpp)],
            env,
        )
        require(
            hdr.name in trace and FORBIDDEN_HEADER_RE.search(trace) is None,
            f"{abi} standalone header {hdr.name} leaked RmlUi/STL header:\n{trace}",
        )

    print(f"=== [{abi}] Configuring & building nova_ui_tests ===", flush=True)
    build_dir = out_dir / abi
    cfg_cmd = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        str(UI_DIR),
        "-B",
        str(build_dir),
        f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
        f"-DCMAKE_PROJECT_NovaUi_INCLUDE={default_stack_probe(out_dir).as_posix()}",
        "-DNOVA_BUILD_UI_TESTS=ON",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    ]
    run_cmd(out_dir, f"{abi}_configure", cfg_cmd, env)
    run_cmd(
        out_dir,
        f"{abi}_build",
        ["cmake", "--build", str(build_dir), "--target", "nova_ui_tests", "--parallel", "6"],
        env,
        timeout=600,
    )

    # Audit CMakeCache & compile_commands & link map & static library symbols for ZERO FreeType / SVG / Lottie.
    audit_cmake_cache(build_dir / "CMakeCache.txt")
    compile_db_path = build_dir / "compile_commands.json"
    require(compile_db_path.is_file(), f"missing compile_commands.json: {compile_db_path}")
    compile_db = strict_json_loads(compile_db_path.read_text(encoding="utf-8"))
    require(isinstance(compile_db, list) and len(compile_db) > 0, f"{abi}: empty compile_commands.json")
    map_path = build_dir / "nova_ui_tests.map"
    require(map_path.is_file(), f"missing link map: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    audit_forbidden_symbols(map_text, f"{abi}:nova_ui_tests.map")

    rml_libs = sorted(build_dir.rglob("librmlui*.a"))
    require(bool(rml_libs), f"{abi}: could not locate librmlui*.a")
    nm_text = run_cmd(out_dir, f"{abi}_rmlui_nm", ["emnm", "--defined-only", str(rml_libs[0])], env)
    audit_forbidden_symbols(nm_text, f"{abi}:{rml_libs[0].name}")

    # Run nova_ui_tests in Node.js!
    exe_path = build_dir / "nova_ui_tests.js"
    require(exe_path.is_file(), f"missing test binary: {exe_path}")
    test_out = run_cmd(out_dir, f"{abi}_run_tests", ["node", str(exe_path)], env)
    print(f"--- [{abi}] output ---\n{test_out}", flush=True)

    for unit in EXPECTED_UNITS:
        require(f"PASS {unit} " in test_out, f"{abi}: missing pass line for {unit}")
    require("PASS G11-CORE " in test_out, f"{abi}: missing pass line for G11-CORE")
    require(re.search(r"^PASS G11-HUD pairs=[1-9]\d* hits=[1-9]\d*$", test_out, re.M) is not None,
            f"{abi}: missing G11-HUD alternating labels and cache hit evidence")
    require("NOVA_UI_TESTS passed_units=18/18 failures=0" in test_out, f"{abi}: test summary mismatch")
    require("C15_STACK bytes=65536" in test_out, "expected default 64 KiB Emscripten stack")
    summarize_costs(test_out, out_dir)

    report["targets"][abi] = {
        "compilerVersion": comp_ver.splitlines()[0],
        "mapBytes": map_path.stat().st_size,
        "rmluiLib": rml_libs[0].name,
        "rmluiSymbolLines": len(nm_text.splitlines()),
        "binaryBytes": exe_path.stat().st_size,
        "passedUnits": 18,
        "stackBytes": 65536,
        "stackOverflowCheck": 2,
        "costSummary": "costs.json",
        "failures": 0,
        "outputLines": test_out.splitlines(),
    }

    report_text = strict_json_dumps(report, ensure_ascii=False) + "\n"
    strict_json_loads(report_text)
    (out_dir / "verify_report.json").write_text(report_text, encoding="utf-8", newline="\n")
    print("PASS: 18/18 deterministic fixture units on Emscripten WASM (0 failures, 0 leaks; Win32 GDI retired per ADR-0021).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
