"""Emscripten wasm32 E2E & endurance stress verification driver for tests/stress_unicode_i18n/.

Chains Foundation String -> Localization -> Reflection Variant
-> DynamicGlyphAtlas -> UI (RmlUi) on Emscripten wasm32 (Node),
verifying zero STL violations, zero Foundation memory leaks, honesty invariants
(certified=false / certifiedShaping=false never spoofed), and 100% deterministic parity.
"""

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
REPO_ROOT = HERE.parents[1]
DEFAULT_OUT_DIR = Path(tempfile.gettempdir()) / "nova_stress_unicode_i18n"
DEFAULT_RMLUI_DIR = Path(
    os.environ.get("RMLUI_SOURCE_DIR")
    or str(Path.home() / ".nova_toolchains/deps/rmlui-58c75153")
)
DEFAULT_TOOLCHAIN_ROOT = Path(
    os.environ.get("NOVA_TOOLCHAIN_ROOT")
    or str(Path.home() / ".nova_toolchains")
)

EXPECTED_RMLUI_COMMIT = "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad"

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
    r"forward_list|queue|stack|array|tuple|memory|algorithm|functional|optional|variant|any|span|"
    r"iostream|sstream|fstream|regex|filesystem|chrono|random|numeric|iterator|format|ranges|bitset)\s*>"
)

DISALLOWED_STD_QUALIFIED_RE = re.compile(
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|nothrow|"
    r"is_trivially_copyable_v|is_standard_layout_v|is_trivially_destructible_v|"
    r"is_same_v|underlying_type_t|enable_if_t|remove_reference_t|initializer_list|nullptr_t)\b)"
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
    "PIPELINE_END_TO_END_MULTISCRIPT",
    "UNICODE_TABLE_RELOAD",
    "REFLECTION_VARIANT_COW_UNICODE_STRESS",
    "GLYPH_ATLAS_MULTISCRIPT_EVICTION_STRESS",
    "UI_RMLUI_LOCALE_SWITCH_IME_STRESS",
    "CORRUPTION_FAILURE_RECOVERY_CLOSED_LOOP",
    "ENDURANCE_DETERMINISTIC_SEEDED_STRESS",
)

SUITE_PASS_RE = re.compile(r"^PASS (\w+) checks=([1-9]\d*) leaks=0 fp=([0-9a-f]{16})$", re.M)
SUMMARY_RE = re.compile(
    r"^STRESS_UNICODE_I18N suites=(\d+)/(\d+) checks=(\d+) failures=(\d+) "
    r"allocs=(\d+)/(\d+) leaks=(\d+) overall_fp=([0-9a-f]{16})$",
    re.M,
)
HEX16_RE = re.compile(r"^[0-9a-f]{16}$")


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def strip_cpp_comments(src: str) -> str:
    no_block = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    return re.sub(r"//[^\n]*", "", no_block)


def is_reparse_or_symlink(path: Path) -> bool:
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    return bool(attrs & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400))


def parse_json_strict(text: str, label: str):
    require("\x00" not in text, f"{label}: NUL byte in JSON")
    require(not text.startswith("\ufeff"), f"{label}: unexpected UTF-8 BOM in JSON")

    def reject_constant(val: str):
        raise RuntimeError(f"{label}: non-standard JSON constant forbidden: {val!r}")

    def check_dups(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise RuntimeError(f"{label}: duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    def reject_nonfinite(node: object) -> None:
        if isinstance(node, float):
            require(math.isfinite(node), f"{label}: non-finite JSON float {node!r}")
        elif isinstance(node, dict):
            for v in node.values():
                reject_nonfinite(v)
        elif isinstance(node, list):
            for v in node:
                reject_nonfinite(v)

    parsed = json.loads(text, parse_constant=reject_constant, object_pairs_hook=check_dups)
    reject_nonfinite(parsed)
    return parsed


def assert_out_of_repo(path: Path, label: str, extra_forbidden_roots: tuple[Path, ...] = ()) -> None:
    raw_str = str(path)
    require(bool(raw_str) and "\x00" not in raw_str, f"{label}: invalid path {raw_str!r}")
    for ch in raw_str:
        require(ord(ch) >= 0x20, f"{label}: control character in path {raw_str!r}")
    abs_path = Path(os.path.abspath(raw_str))
    for cand in (abs_path, *abs_path.parents):
        require(not is_reparse_or_symlink(cand), f"{label} must not traverse symlink/reparse point: {cand}")
    resolved = abs_path.resolve()
    require(resolved != resolved.parent, f"{label} must not be a filesystem/drive root: {resolved}")
    require(not (resolved.exists() and not resolved.is_dir()), f"{label} exists and is not a directory: {resolved}")
    roots = (REPO_ROOT.resolve(), *(r.resolve() for r in extra_forbidden_roots))
    for root in roots:
        require(
            not resolved.is_relative_to(root) and not root.is_relative_to(resolved),
            f"{label} must be strictly disjoint from {root}: {resolved}",
        )


def build_tool_env(out_dir: Path) -> dict[str, str]:
    tmp_dir = out_dir / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env = dict(
        os.environ,
        TEMP=str(tmp_dir),
        TMP=str(tmp_dir),
        TMPDIR=str(tmp_dir),
        PYTHONDONTWRITEBYTECODE="1",
    )
    em_cache_raw = env.get("EM_CACHE", "").strip()
    if em_cache_raw:
        em_cache_cand = Path(em_cache_raw).resolve()
        if em_cache_cand.is_relative_to(REPO_ROOT.resolve()):
            em_cache = out_dir / "em_cache"
        else:
            em_cache = em_cache_cand
    else:
        em_cache = out_dir / "em_cache"
    em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)

    tc_root_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    tc_root = Path(tc_root_raw) if tc_root_raw else DEFAULT_TOOLCHAIN_ROOT
    extra_paths: list[str] = []
    if tc_root.is_dir():
        candidates = [
            tc_root / "emsdk" / "install" / "emscripten",
            tc_root / "emsdk" / "install" / "bin",
            tc_root / "emsdk" / "upstream" / "emscripten",
            tc_root / "emsdk" / "upstream" / "bin",
            tc_root,
            tc_root / "emsdk",
        ]
        em_cfg = tc_root / "emsdk" / ".emscripten"
        if em_cfg.is_file() and not env.get("EM_CONFIG"):
            env["EM_CONFIG"] = str(em_cfg)
        node_root = tc_root / "emsdk" / "node"
        if node_root.is_dir():
            for child in sorted(node_root.iterdir()):
                if (child / "bin").is_dir():
                    candidates.append(child / "bin")
        for p in candidates:
            if p.is_dir():
                s = str(p)
                if s not in extra_paths:
                    extra_paths.append(s)
    if extra_paths:
        existing = env.get("PATH", "")
        if tc_root_raw:
            env["PATH"] = os.pathsep.join(extra_paths) + (os.pathsep + existing if existing else "")
        else:
            env["PATH"] = existing + (os.pathsep if existing else "") + os.pathsep.join(extra_paths)
    return env


def resolve_tool(name: str, env: dict[str, str]) -> list[str]:
    require(bool(name) and "\x00" not in name, f"invalid tool name: {name!r}")
    exe = shutil.which(name, path=env.get("PATH"))
    require(exe is not None, f"required tool not found on PATH: {name}")
    if os.name == "nt" and exe.lower().endswith((".bat", ".cmd")):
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
    require(len(args) >= 1, f"{log_name}: empty command")
    require(timeout > 0, f"{log_name}: timeout must be > 0, got {timeout}")
    str_args = [str(a) for a in args[1:]]
    for arg in str_args:
        require("\x00" not in arg, f"{log_name}: NUL byte in argument {arg!r}")
    cmd = [*resolve_tool(str(args[0]), env), *str_args]
    try:
        proc = subprocess.run(
            cmd,
            cwd=cwd or out_dir,
            env=env,
            shell=False,
            stdin=subprocess.DEVNULL,
            timeout=timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
    except subprocess.TimeoutExpired as exc:
        partial = exc.stdout if isinstance(exc.stdout, bytes) else b""
        (out_dir / f"{log_name}.log").write_bytes(partial)
        raise RuntimeError(f"{log_name} timed out after {timeout}s: {' '.join(cmd)}") from exc

    (out_dir / f"{log_name}.log").write_bytes(proc.stdout)
    text = proc.stdout.decode(encoding="utf-8", errors="replace").replace("\r", "").strip()
    if proc.returncode != 0:
        print(f"=== FAILED: {log_name} ({' '.join(cmd)}) ===", file=sys.stderr)
        print(text[-6000:], file=sys.stderr)
        proc.check_returncode()
    return text


def audit_cmake_cache(cache_path: Path) -> None:
    require(cache_path.is_file(), f"missing CMakeCache.txt: {cache_path}")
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


def audit_own_source_zero_stl(src_path: Path) -> None:
    require(src_path.is_file(), f"missing source file: {src_path}")
    src = src_path.read_text(encoding="utf-8")
    code = strip_cpp_comments(src)
    require(re.search(r"#\s*include\s*[<\"].*RmlUi|\bRml::", code) is None, f"RmlUi leakage in {src_path}")
    banned_includes = BANNED_STL_INCLUDE_RE.search(code)
    require(banned_includes is None, f"STL header forbidden by ADR-0012 in {src_path}: {banned_includes.group(0) if banned_includes else ''}")
    require(re.search(r"\busing\s+namespace\s+std\b", code) is None, f"using namespace std in {src_path}")
    bad_std = DISALLOWED_STD_QUALIFIED_RE.search(code)
    require(bad_std is None, f"Disallowed std:: usage (ADR-0012) in {src_path}: {bad_std.group(0) if bad_std else ''}")


def audit_honesty_invariants(own_sources: list[Path]) -> dict[str, object]:
    """Verify certified=false / certifiedShaping=false are NEVER faked across tests & engine bridges."""
    engine_files = [
        REPO_ROOT / "engine" / "localization" / "complex_text.hpp",
        REPO_ROOT / "engine" / "localization" / "complex_text.cpp",
        REPO_ROOT / "engine" / "localization" / "localization_server.hpp",
        REPO_ROOT / "engine" / "localization" / "localization_server.cpp",
        REPO_ROOT / "engine" / "ui" / "ui_system.hpp",
        REPO_ROOT / "engine" / "ui" / "rmlui_bridge.cpp",
        REPO_ROOT / "engine" / "ui" / "rmlui_font_bridge.cpp",
    ]
    spoof_re = re.compile(r"\bcertified(?:Shaping)?\s*=\s*true\b")
    checked_files: list[str] = []
    for path in [*own_sources, *engine_files]:
        require(path.is_file(), f"honesty audit missing file: {path}")
        code = strip_cpp_comments(path.read_text(encoding="utf-8"))
        hit = spoof_re.search(code)
        require(hit is None, f"Honesty invariant violated in {path}: {hit.group(0) if hit else ''}")
        checked_files.append(path.relative_to(REPO_ROOT).as_posix())

    for rel, required_re in (
        ("engine/localization/complex_text.cpp", r"\bcertified\s*=\s*false\b"),
        ("engine/localization/localization_server.cpp", r"\bcertified\s*=\s*false\b"),
        ("engine/ui/rmlui_bridge.cpp", r"\bcertifiedShaping\s*=\s*false\b"),
        ("engine/ui/rmlui_font_bridge.cpp", r"\bcertifiedShaping\s*=\s*false\b"),
        ("tests/stress_unicode_i18n/test_stress_unicode_i18n.cpp", r"!\s*caps\.certified\b|caps\.certified\s*==\s*false\b"),
        ("tests/stress_unicode_i18n/test_stress_unicode_i18n.cpp", r"ShapeText\s*\([^\n;]+\)\.IsErr\(\)"),
        ("tests/stress_unicode_i18n/reflection_stage.hpp", r"\bIsHonestUncertifiedCapability\b"),
    ):
        code = strip_cpp_comments((REPO_ROOT / rel).read_text(encoding="utf-8"))
        require(re.search(required_re, code) is not None, f"Honesty assertion missing in {rel}: {required_re}")

    return {
        "certifiedAlwaysFalse": True,
        "certifiedShapingAlwaysFalse": True,
        "filesAudited": len(checked_files),
    }


def audit_compile_commands(cc_path: Path, own_tus: list[Path]) -> int:
    require(cc_path.is_file(), f"missing compile_commands.json: {cc_path}")
    entries = parse_json_strict(cc_path.read_text(encoding="utf-8"), str(cc_path))
    require(isinstance(entries, list) and len(entries) > 0, f"invalid compile_commands.json: {cc_path}")
    expected_files = {p.resolve() for p in own_tus}
    matched: set[Path] = set()
    for entry in entries:
        require(isinstance(entry, dict) and "file" in entry and "command" in entry, "malformed compile_commands entry")
        src = Path(entry["file"]).resolve()
        if src in expected_files:
            tokens = entry["command"].split()
            for flag in OWN_FLAGS:
                require(flag in tokens, f"Missing required flag {flag} for {src} in {cc_path}")
            matched.add(src)
    require(matched == expected_files, f"compile_commands.json missing own TUs: {expected_files - matched}")
    return len(matched)


def assert_zero_pycache(directory: Path) -> None:
    caches = list(directory.rglob("__pycache__"))
    pycs = list(directory.rglob("*.pyc"))
    require(not caches and not pycs, f"Bytecode artifacts found under {directory}: {caches + pycs}")


def validate_report_json(report_path: Path) -> None:
    parsed = parse_json_strict(report_path.read_text(encoding="utf-8"), str(report_path))
    require(isinstance(parsed, dict), "verify_report.json must be a JSON object")
    require(parsed.get("slice") == "tests/stress_unicode_i18n", "unexpected report slice")
    require(parsed.get("rmluiCommit") == EXPECTED_RMLUI_COMMIT, "unexpected report rmluiCommit")
    require(parsed.get("rmluiDirty") is False, "report rmluiDirty must be False")
    require(parsed.get("deterministicRepeatParity") is True, "report deterministicRepeatParity must be True")
    honesty = parsed.get("honestyInvariant")
    require(
        isinstance(honesty, dict)
        and honesty.get("certifiedAlwaysFalse") is True
        and honesty.get("certifiedShapingAlwaysFalse") is True,
        f"invalid honestyInvariant in report: {honesty!r}",
    )
    wasm = parsed.get("targets", {}).get("wasm")
    require(isinstance(wasm, dict), "missing targets.wasm in report")
    require(wasm.get("suites") == f"{len(EXPECTED_SUITES)}/{len(EXPECTED_SUITES)}", "invalid suites count in report")
    require(isinstance(wasm.get("checks"), int) and wasm["checks"] > 0, "invalid checks count in report")
    require(wasm.get("failures") == 0 and wasm.get("leaks") == 0, "nonzero failures/leaks in report")
    require(
        isinstance(wasm.get("allocs"), int)
        and wasm["allocs"] > 0
        and wasm["allocs"] == wasm.get("deallocs"),
        "alloc/dealloc mismatch in report",
    )
    fp = wasm.get("overallFingerprint", "")
    require(isinstance(fp, str) and HEX16_RE.match(fp) is not None and fp != "0000000000000000", "invalid overallFingerprint")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT_DIR)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    args = parser.parse_args()

    rmlui_dir = args.rmlui_dir.resolve()
    assert_out_of_repo(args.output, "--output", extra_forbidden_roots=(rmlui_dir,))
    out_dir = args.output.resolve()
    require((rmlui_dir / "CMakeLists.txt").is_file(), f"missing locked RmlUi dir: {rmlui_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    env = build_tool_env(out_dir)
    assert_out_of_repo(Path(env["EM_CACHE"]), "EM_CACHE")

    # 1. Verify locked RmlUi checkout has ZERO local vendor patches.
    rml_status = run_cmd(out_dir, "rmlui_git_status", ["git", "-C", str(rmlui_dir), "status", "--short"], env, timeout=60)
    require(rml_status == "", f"locked RmlUi checkout is dirty: {rml_status!r}")
    rml_commit = run_cmd(out_dir, "rmlui_git_rev", ["git", "-C", str(rmlui_dir), "rev-parse", "HEAD"], env, timeout=60)
    require(rml_commit == EXPECTED_RMLUI_COMMIT, f"unexpected RmlUi commit: {rml_commit}")

    node_ver = run_cmd(out_dir, "node_version", ["node", "--version"], env, timeout=30)
    own_sources = [
        HERE / "unicode_corpus.hpp",
        HERE / "reflection_stage.hpp",
        HERE / "reflection_stage.cpp",
        HERE / "test_stress_unicode_i18n.cpp",
    ]
    for src in own_sources:
        audit_own_source_zero_stl(src)
    honesty_report = audit_honesty_invariants(own_sources)

    engine_includes = [
        f"-I{HERE}",
        *[
            f"-I{REPO_ROOT / 'engine' / p}"
            for p in (
                "ui",
                "localization",
                "reflection",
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
        ],
    ]

    report: dict = {
        "slice": "tests/stress_unicode_i18n",
        "emCache": env["EM_CACHE"],
        "rmluiCommit": rml_commit,
        "rmluiDirty": False,
        "nodeVersion": node_ver,
        "honestyInvariant": honesty_report,
        "targets": {},
    }

    audit_tus = [HERE / "test_stress_unicode_i18n.cpp", HERE / "reflection_stage.cpp"]

    abi = "wasm"
    compiler = "em++"
    print(f"=== [{abi}] Checking compiler & zero-STL/zero-RmlUi include closure (-H) ===", flush=True)
    comp_ver = run_cmd(out_dir, f"{abi}_compiler_version", [compiler, "--version"], env, timeout=60)

    # Compile standalone reflection_stage.hpp probe + all own TUs WITHOUT RmlUi include path
    # to prove standalone compilability and zero RmlUi/STL header leakage!
    audit_dir = out_dir / f"header_audit_{abi}"
    audit_dir.mkdir(parents=True, exist_ok=True)
    hdr_probe = audit_dir / "reflection_stage_standalone_probe.cpp"
    hdr_probe.write_text('#include "reflection_stage.hpp"\n', encoding="utf-8")
    for tu in [hdr_probe, *audit_tus]:
        trace = run_cmd(
            out_dir,
            f"{abi}_header_closure_{tu.stem}",
            [
                compiler,
                *OWN_FLAGS,
                *engine_includes,
                "-H",
                "-c",
                str(tu),
                "-o",
                str(audit_dir / f"{tu.stem}.o"),
            ],
            env,
            timeout=180,
        )
        require(
            FORBIDDEN_HEADER_RE.search(trace) is None,
            f"{abi} {tu.name} leaked forbidden RmlUi/STL header:\n{trace}",
        )

    print(f"=== [{abi}] Configuring & building stress_unicode_i18n ===", flush=True)
    build_dir = out_dir / abi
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
    run_cmd(out_dir, f"{abi}_configure", cfg_cmd, env, timeout=240)
    run_cmd(
        out_dir,
        f"{abi}_build",
        ["cmake", "--build", str(build_dir), "--target", "stress_unicode_i18n", "--parallel", "6"],
        env,
        timeout=600,
    )

    # Audit CMakeCache, compile_commands, link map, and RmlUi static library for zero FreeType / SVG / Lottie.
    audit_cmake_cache(build_dir / "CMakeCache.txt")
    audited_tus = audit_compile_commands(build_dir / "compile_commands.json", audit_tus)
    map_path = build_dir / "stress_unicode_i18n.map"
    require(map_path.is_file(), f"missing link map: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    audit_forbidden_symbols(map_text, f"{abi}:stress_unicode_i18n.map")

    rml_libs = list(build_dir.rglob("librmlui*.a"))
    require(bool(rml_libs), f"{abi}: could not locate librmlui*.a")
    nm_tool = "emnm" if shutil.which("emnm", path=env.get("PATH")) else "llvm-nm"
    nm_text = run_cmd(out_dir, f"{abi}_rmlui_nm", [nm_tool, "--defined-only", str(rml_libs[0])], env, timeout=120)
    audit_forbidden_symbols(nm_text, f"{abi}:{rml_libs[0].name}")

    # Verify generated JS + valid WASM binary magic, then run twice for 100% deterministic parity.
    exe_path = build_dir / "stress_unicode_i18n.js"
    wasm_path = exe_path.with_suffix(".wasm")
    require(exe_path.is_file(), f"missing binary: {exe_path}")
    require(wasm_path.is_file() and wasm_path.read_bytes()[:4] == b"\x00asm", f"invalid wasm binary: {wasm_path}")

    test_out = run_cmd(out_dir, f"{abi}_run_tests", ["node", str(exe_path)], env, timeout=240)
    test_out_repeat = run_cmd(out_dir, f"{abi}_run_tests_repeat", ["node", str(exe_path)], env, timeout=240)
    require(test_out == test_out_repeat, "Emscripten wasm32 repeated run output/fingerprint mismatch!")
    print(f"--- [{abi}] output ---\n{test_out}", flush=True)

    require(re.search(r"^FAIL\b", test_out, re.M) is None, f"{abi}: FAIL line detected in test output")
    results = SUITE_PASS_RE.findall(test_out)
    names = tuple(name for name, _, _ in results)
    require(names == EXPECTED_SUITES, f"{abi}: unexpected suite results: {names}")
    for name, _, suite_fp in results:
        require(suite_fp != "0000000000000000", f"{abi}: degenerate zero fingerprint in {name}")

    m = SUMMARY_RE.search(test_out)
    require(m is not None, f"{abi}: missing STRESS_UNICODE_I18N summary line")
    passed_suites, total_suites = int(m.group(1)), int(m.group(2))
    checks, failures = int(m.group(3)), int(m.group(4))
    allocs, deallocs, leaks = int(m.group(5)), int(m.group(6)), int(m.group(7))
    overall_fp = m.group(8)

    require(passed_suites == total_suites == len(EXPECTED_SUITES), f"{abi}: suites {passed_suites}/{total_suites}")
    require(checks == sum(int(count) for _, count, _ in results), f"{abi}: inconsistent check total: {checks}")
    require(failures == 0, f"{abi}: failures={failures}")
    require(leaks == 0 and allocs == deallocs and allocs > 0, f"{abi}: allocs={allocs}/{deallocs} leaks={leaks}")
    require(overall_fp != "0000000000000000", f"{abi}: degenerate zero overall_fp")

    parsed = {
        "suites": f"{passed_suites}/{total_suites}",
        "checks": checks,
        "failures": failures,
        "allocs": allocs,
        "deallocs": deallocs,
        "leaks": leaks,
        "overallFingerprint": overall_fp,
    }
    report["targets"][abi] = {
        "compilerVersion": comp_ver.splitlines()[0],
        "auditedOwnTus": audited_tus,
        "mapBytes": map_path.stat().st_size,
        "rmluiLib": rml_libs[0].name,
        "rmluiSymbolLines": len(nm_text.splitlines()),
        "binaryBytes": exe_path.stat().st_size,
        "wasmBytes": wasm_path.stat().st_size,
        **parsed,
        "outputLines": test_out.splitlines(),
    }
    report["deterministicRepeatParity"] = True

    report_path = out_dir / "verify_report.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False) + "\n", encoding="utf-8")
    validate_report_json(report_path)
    assert_zero_pycache(HERE)

    print(
        f"ALL CHECKS PASSED: suites={parsed['suites']} checks={parsed['checks']} failures=0 "
        f"allocs={parsed['allocs']}/{parsed['deallocs']} leaks=0 overall_fp={parsed['overallFingerprint']} "
        f"honesty=OK wasm32 repeat parity=100%"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
