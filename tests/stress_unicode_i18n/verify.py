"""Emscripten wasm32 E2E & endurance stress verification driver for tests/stress_unicode_i18n/.

Chains Foundation String -> Localization -> Reflection Variant
-> DynamicGlyphAtlas -> UI (RmlUi) on Emscripten wasm32 (Node),
verifying zero STL violations, zero Foundation memory leaks, and 100% deterministic parity.
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DEFAULT_OUT_DIR = Path("C:/AA/.temp/NovaEngine/e2e-suite-9/verify")
DEFAULT_RMLUI_DIR = Path("C:/AA/.temp/NovaEngine/deps/rmlui-58c75153")
DEFAULT_TOOLCHAIN_ROOT = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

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

SUMMARY_RE = re.compile(
    r"^STRESS_UNICODE_I18N suites=(\d+)/(\d+) checks=(\d+) failures=(\d+) "
    r"allocs=(\d+)/(\d+) leaks=(\d+) overall_fp=([0-9a-f]{16})$",
    re.M,
)


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def build_tool_env(out_dir: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    em_cache_raw = env.get("EM_CACHE", "").strip()
    em_cache = Path(em_cache_raw) if em_cache_raw else (out_dir / "em_cache")
    em_cache.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)
    tc_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    extra_paths: list[str] = []
    if tc_root.is_dir():
        candidates = [
            tc_root,
            tc_root / "emsdk",
            tc_root / "emsdk" / "install" / "emscripten",
            tc_root / "emsdk" / "install" / "bin",
            tc_root / "emsdk" / "upstream" / "emscripten",
            tc_root / "emsdk" / "upstream" / "bin",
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
                extra_paths.append(str(p))
    if extra_paths:
        existing = env.get("PATH", "")
        env["PATH"] = existing + (os.pathsep if existing else "") + os.pathsep.join(extra_paths)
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
    cmd = [*resolve_tool(str(args[0]), env), *[str(a) for a in args[1:]]]
    proc = subprocess.run(
        cmd,
        cwd=cwd or out_dir,
        env=env,
        timeout=timeout,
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


def audit_own_source_zero_stl(src_path: Path) -> None:
    src = src_path.read_text(encoding="utf-8")
    require(re.search(r"#\s*include\s*[<\"].*RmlUi|\bRml::", src) is None, f"RmlUi leakage in {src_path}")
    banned_includes = re.search(
        r"#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|unordered_set|set|list|deque|"
        r"memory|algorithm|functional|optional|variant|span|iostream|sstream|fstream|regex|filesystem)\s*>",
        src,
    )
    require(banned_includes is None, f"STL header forbidden by ADR-0012 in {src_path}: {banned_includes}")
    require(re.search(r"\busing\s+namespace\s+std\b", src) is None, f"using namespace std in {src_path}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT_DIR)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    args = parser.parse_args()

    out_dir = args.output.resolve()
    rmlui_dir = args.rmlui_dir.resolve()
    require(not out_dir.is_relative_to(REPO_ROOT), f"output dir must be out-of-repo: {out_dir}")
    require((rmlui_dir / "CMakeLists.txt").is_file(), f"missing locked RmlUi dir: {rmlui_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    env = build_tool_env(out_dir)

    # 1. Verify locked RmlUi checkout has ZERO local vendor patches.
    rml_status = run_cmd(out_dir, "rmlui_git_status", ["git", "-C", str(rmlui_dir), "status", "--short"], env)
    require(rml_status == "", f"locked RmlUi checkout is dirty: {rml_status!r}")
    rml_commit = run_cmd(out_dir, "rmlui_git_rev", ["git", "-C", str(rmlui_dir), "rev-parse", "HEAD"], env)
    require(rml_commit == "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad", f"unexpected RmlUi commit: {rml_commit}")

    node_ver = run_cmd(out_dir, "node_version", ["node", "--version"], env)
    own_sources = [
        HERE / "unicode_corpus.hpp",
        HERE / "reflection_stage.hpp",
        HERE / "reflection_stage.cpp",
        HERE / "test_stress_unicode_i18n.cpp",
    ]
    for src in own_sources:
        audit_own_source_zero_stl(src)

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
        "targets": {},
    }

    audit_tus = [HERE / "test_stress_unicode_i18n.cpp", HERE / "reflection_stage.cpp"]

    abi = "wasm"
    compiler = "em++"
    print(f"=== [{abi}] Checking compiler & zero-STL/zero-RmlUi include closure (-H) ===", flush=True)
    comp_ver = run_cmd(out_dir, f"{abi}_compiler_version", [compiler, "--version"], env)

    # Compile all own TUs WITHOUT RmlUi include path to prove zero RmlUi/STL header leakage!
    audit_dir = out_dir / f"header_audit_{abi}"
    audit_dir.mkdir(parents=True, exist_ok=True)
    for tu in audit_tus:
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
    run_cmd(out_dir, f"{abi}_configure", cfg_cmd, env)
    run_cmd(
        out_dir,
        f"{abi}_build",
        ["cmake", "--build", str(build_dir), "--target", "stress_unicode_i18n", "--parallel", "6"],
        env,
        timeout=600,
    )

    # Audit CMakeCache, link map, and RmlUi static library for zero FreeType / SVG / Lottie.
    audit_cmake_cache(build_dir / "CMakeCache.txt")
    map_path = build_dir / "stress_unicode_i18n.map"
    require(map_path.is_file(), f"missing link map: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    audit_forbidden_symbols(map_text, f"{abi}:stress_unicode_i18n.map")

    rml_libs = list(build_dir.rglob("librmlui*.a"))
    require(bool(rml_libs), f"{abi}: could not locate librmlui*.a")
    nm_tool = "emnm" if shutil.which("emnm", path=env.get("PATH")) else "llvm-nm"
    nm_text = run_cmd(out_dir, f"{abi}_rmlui_nm", [nm_tool, "--defined-only", str(rml_libs[0])], env)
    audit_forbidden_symbols(nm_text, f"{abi}:{rml_libs[0].name}")

    # Execute stress_unicode_i18n twice to verify 100% deterministic output parity!
    exe_path = build_dir / "stress_unicode_i18n.js"
    require(exe_path.is_file(), f"missing binary: {exe_path}")
    test_out = run_cmd(out_dir, f"{abi}_run_tests", ["node", str(exe_path)], env)
    test_out_repeat = run_cmd(out_dir, f"{abi}_run_tests_repeat", ["node", str(exe_path)], env)
    require(test_out == test_out_repeat, "Emscripten wasm32 repeated run output/fingerprint mismatch!")
    print(f"--- [{abi}] output ---\n{test_out}", flush=True)

    results = re.findall(r"^PASS (\w+) checks=([1-9]\d*) leaks=0 fp=[0-9a-f]{16}$", test_out, re.M)
    names = tuple(name for name, _ in results)
    require(names == EXPECTED_SUITES, f"{abi}: unexpected suite results: {names}")

    m = SUMMARY_RE.search(test_out)
    require(m is not None, f"{abi}: missing STRESS_UNICODE_I18N summary line")
    passed_suites, total_suites = int(m.group(1)), int(m.group(2))
    checks, failures = int(m.group(3)), int(m.group(4))
    allocs, deallocs, leaks = int(m.group(5)), int(m.group(6)), int(m.group(7))
    overall_fp = m.group(8)

    require(passed_suites == total_suites == len(EXPECTED_SUITES), f"{abi}: suites {passed_suites}/{total_suites}")
    require(checks == sum(int(count) for _, count in results), f"{abi}: inconsistent check total: {checks}")
    require(failures == 0, f"{abi}: failures={failures}")
    require(leaks == 0 and allocs == deallocs and allocs > 0, f"{abi}: allocs={allocs}/{deallocs} leaks={leaks}")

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
        "mapBytes": map_path.stat().st_size,
        "rmluiLib": rml_libs[0].name,
        "rmluiSymbolLines": len(nm_text.splitlines()),
        "binaryBytes": exe_path.stat().st_size,
        **parsed,
        "outputLines": test_out.splitlines(),
    }
    report["deterministicRepeatParity"] = True

    (out_dir / "verify_report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(
        f"ALL CHECKS PASSED: suites={parsed['suites']} checks={parsed['checks']} failures=0 "
        f"allocs={parsed['allocs']}/{parsed['deallocs']} leaks=0 overall_fp={parsed['overallFingerprint']} "
        f"wasm32 repeat parity=100%"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
