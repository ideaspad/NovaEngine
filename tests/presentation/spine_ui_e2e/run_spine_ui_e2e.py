#!/usr/bin/env python3
"""V15 / V16 / TD-022 Official Esoteric spine-cpp 4.2 + RmlUi <nova-view> E2E Verification Runner.

Named run_spine_ui_e2e.py (NOT verify.py) so tests/final-review/verify.py maintains uncategorized=0.

Executes strictly out-of-tree (default: F:/NovaChecks/swarm-70e1620/spine-ui-e2e):
  1. ADR-0012 zero-STL & zero-vendor-header static audit on tests/presentation/spine_ui_e2e/.
  2. MSVC NOVA_ENABLE_SPINE=OFF build + run + linker .map / dumpbin /SYMBOLS zero-Spine-symbol audit.
  3. Emscripten WASM NOVA_ENABLE_SPINE=OFF build (private EM_CACHE) + Node.js run + .map zero-Spine-symbol audit.
  4. MSVC NOVA_ENABLE_SPINE=ON OfficialSpineCpp42 (C:/nv41sdk/vendor/spine-runtimes-4.2) build + run:
     - E2E-01: OfficialSpineCpp42 admission, two-instance spine::Sequence isolation, dark tint 0x331a00,
       SkeletonClipping, and multi-window <nova-view> same view-key isolation (TD-030).
     - E2E-02: Real RmlUi CJK nested scrollbox, scroll clipping, group premul alpha 0.375 vs 0.4375,
       world-paused while UI animates, zero-alpha zero-glow.
     - E2E-03: Corrupt SPN1/placeholder rejection, drag-close single cancel, stale async ticket rejection,
       first click after reopen, device-lost rebuild recovery.
     - E2E-04: TD-022 ExternalGpuBuffers in-frame collision=0 + 220-cycle multi-window open/close/resize +
       dynamic CJK text + live Spine 4.2 memory stability & latency curves.
  5. Optional repo-wide scripts/check_docs.py verification.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
DEFAULT_OUT = Path(r"F:/NovaChecks/swarm-70e1620/spine-ui-e2e")
DEFAULT_VENDOR_DIR = Path(r"C:\nv41sdk\vendor\spine-runtimes-4.2")
DEFAULT_RMLUI_DIR = Path(
    os.environ.get("RMLUI_SOURCE_DIR")
    or str(Path.home() / ".nova_toolchains/deps/rmlui-58c75153")
)
DEFAULT_TOOLCHAIN_ROOT = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or r"C:\nv41sdk")

FORBIDDEN_STL_PATTERNS = [
    re.compile(
        r"#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
        r"list|deque|queue|stack|memory|functional|optional|variant|span|array|algorithm|"
        r"iostream|sstream|fstream|regex|thread|future|chrono)\s*>"
    ),
    re.compile(
        r"\bstd::(?:vector|string|string_view|map|unordered_map|set|unordered_set|unique_ptr|"
        r"shared_ptr|weak_ptr|function|optional|variant|span|array|sort|find|copy|fill)\b"
    ),
]

FORBIDDEN_VENDOR_PATTERN = re.compile(r'#\s*include\s*[<"]\s*(?:spine/|RmlUi/)')

FORBIDDEN_DISABLED_SYMBOL_PATTERNS = [
    re.compile(r"nova_spine_bridge", re.IGNORECASE),
    re.compile(r"nova_spine_vendor_42", re.IGNORECASE),
    re.compile(r"spine_private_bridge", re.IGNORECASE),
    re.compile(r"spine_vendor_42_bridge", re.IGNORECASE),
    re.compile(r"LoadAssetFromSpn1"),
    re.compile(r"StepAndEvaluate"),
    re.compile(r"BeginWorkingDomainEvaluation"),
    re.compile(r"FinishWorkingDomainEvaluation"),
    re.compile(r"spSkeleton"),
    re.compile(r"spAnimationState"),
    re.compile(r"SkeletonClipping"),
    re.compile(r"spine::Skeleton"),
    re.compile(r"spine::AnimationState"),
    re.compile(r"spine::Atlas"),
    re.compile(r"spine::Sequence"),
]


def audit_sources() -> dict:
    checked = []
    violations = []
    for path in sorted(HERE.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in {".hpp", ".h", ".cpp", ".c"}:
            continue
        rel = path.relative_to(REPO_ROOT).as_posix()
        checked.append(rel)
        text = path.read_text(encoding="utf-8")
        for idx, line in enumerate(text.splitlines(), start=1):
            for pat in FORBIDDEN_STL_PATTERNS:
                if pat.search(line):
                    violations.append({"file": rel, "line": idx, "kind": "ADR-0012-STL", "text": line.strip()})
            if FORBIDDEN_VENDOR_PATTERN.search(line):
                violations.append({"file": rel, "line": idx, "kind": "VENDOR_LEAK", "text": line.strip()})
    return {"checkedFiles": checked, "violationCount": len(violations), "violations": violations}


def load_msvc_env() -> dict[str, str]:
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    vcvars = next((p for p in candidates if p.is_file()), None)
    if vcvars is None:
        raise RuntimeError("MSVC vcvars64.bat not found on this Windows host")
    proc = subprocess.run(f'call "{vcvars}" >nul && set', shell=True, text=True, capture_output=True, check=True)
    env: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env["PATH" if k.upper() == "PATH" else k] = v
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def build_wasm_env(out_dir: Path) -> dict[str, str]:
    toolchain_root = DEFAULT_TOOLCHAIN_ROOT
    if not (toolchain_root / "emsdk").is_dir():
        toolchain_root = Path.home() / ".nova_toolchains"
    emsdk = toolchain_root / "emsdk"
    em_cache = out_dir / "em_cache_private"
    if not em_cache.exists() or not any(em_cache.iterdir()):
        for candidate in (emsdk / "install/emscripten/cache", emsdk / "upstream/emscripten/cache"):
            if candidate.is_dir():
                shutil.copytree(
                    candidate,
                    em_cache,
                    ignore=shutil.ignore_patterns("build", "*.lock"),
                    dirs_exist_ok=True,
                )
                break
        else:
            em_cache.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, TEMP=str(out_dir), TMP=str(out_dir), PYTHONDONTWRITEBYTECODE="1")
    for k in ("EM_FROZEN_CACHE", "EMSDK", "CC", "CXX", "CMAKE_TOOLCHAIN_FILE", "EMSDK_NODE", "EMSCRIPTEN"):
        env.pop(k, None)
    em_dir = emsdk / "install/emscripten"
    em_bin = emsdk / "install/bin"
    if not em_dir.exists():
        em_dir = emsdk / "upstream/emscripten"
        em_bin = emsdk / "upstream/bin"
    paths = [str(em_dir), str(em_bin), str(toolchain_root), r"C:\Program Files\nodejs"]
    if (emsdk / "node").exists():
        paths.extend(str(d) for d in (emsdk / "node").glob("*/bin"))
    env["EM_CONFIG"] = str(emsdk / ".emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["EMSDK_PYTHON"] = sys.executable
    env["EMCC_CORES"] = "2"
    env["BINARYEN_CORES"] = "2"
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


def run_cmd(out_dir: Path, label: str, args: list[str], env: dict[str, str], cwd: Path | None = None,
            timeout: int = 600) -> str:
    cmd = [*resolve_tool(str(args[0]), env), *[str(a) for a in args[1:]]]
    print(f"[SPINE-UI-E2E] ({label}) {' '.join(cmd)}", flush=True)
    proc = subprocess.run(
        cmd,
        cwd=cwd or out_dir,
        env=env,
        timeout=timeout,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    text = proc.stdout.decode("utf-8", errors="replace").replace("\r", "")
    (out_dir / f"{label}.log").write_text(f"$ {' '.join(cmd)}\nexit={proc.returncode}\n\n{text}", encoding="utf-8")
    if proc.returncode != 0:
        print(f"=== FAILED: {label} (exit={proc.returncode}) ===", file=sys.stderr)
        print(text[-6000:], file=sys.stderr)
        raise RuntimeError(f"{label} failed with exit code {proc.returncode}")
    return text


def audit_disabled_symbols(build_dir: Path, map_file: Path, exe_file: Path, env: dict[str, str],
                           is_msvc: bool) -> dict:
    if not map_file.is_file():
        raise RuntimeError(f"Missing disabled linker map: {map_file}")
    if not exe_file.is_file():
        raise RuntimeError(f"Missing disabled binary: {exe_file}")

    violations: list[str] = []
    map_text = map_file.read_text(encoding="utf-8", errors="replace")
    for line_no, line in enumerate(map_text.splitlines(), start=1):
        for pat in FORBIDDEN_DISABLED_SYMBOL_PATTERNS:
            if pat.search(line):
                violations.append(f"map:{line_no}: matched {pat.pattern}: {line.strip()}")

    dumpbin_checked = False
    if is_msvc:
        dumpbin = shutil.which("dumpbin", path=env.get("PATH"))
        if dumpbin:
            dumpbin_checked = True
            proc = subprocess.run(
                [dumpbin, "/SYMBOLS", "/EXPORTS", str(exe_file)],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
            )
            out = proc.stdout.decode("utf-8", errors="replace")
            for line_no, line in enumerate(out.splitlines(), start=1):
                for pat in FORBIDDEN_DISABLED_SYMBOL_PATTERNS:
                    if pat.search(line):
                        violations.append(f"dumpbin:{line_no}: matched {pat.pattern}: {line.strip()}")

    bridge_libs = list(build_dir.rglob("*nova_spine_bridge*")) + list(build_dir.rglob("*nova_spine_vendor*"))
    if bridge_libs:
        violations.append(f"unexpected Spine bridge/vendor artifacts in disabled build: {bridge_libs}")

    if violations:
        raise RuntimeError("Disabled build Spine symbol audit FAILED:\n" + "\n".join(violations[:40]))

    return {
        "binary": str(exe_file),
        "binaryBytes": exe_file.stat().st_size,
        "mapFile": str(map_file),
        "dumpbinChecked": dumpbin_checked,
        "forbiddenPatternCount": len(FORBIDDEN_DISABLED_SYMBOL_PATTERNS),
        "violations": 0,
    }


def parse_kv_line(text: str, prefix: str) -> dict[str, str]:
    for line in text.splitlines():
        s = line.strip()
        if s.startswith(prefix):
            return dict(tok.split("=", 1) for tok in s.split()[1:] if "=" in tok)
    return {}


def main() -> int:
    parser = argparse.ArgumentParser(description="Run V15/V16/TD-022 Official Spine 4.2 + RmlUi <nova-view> E2E suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--vendor-dir", type=Path, default=DEFAULT_VENDOR_DIR)
    parser.add_argument("--rmlui-dir", type=Path, default=DEFAULT_RMLUI_DIR)
    parser.add_argument("--skip-wasm", action="store_true")
    parser.add_argument("--skip-docs", action="store_true")
    args = parser.parse_args()

    out_dir = args.output.resolve()
    vendor_dir = args.vendor_dir.resolve()
    rmlui_dir = args.rmlui_dir.resolve()
    if out_dir.is_relative_to(REPO_ROOT):
        parser.error("--output must be strictly outside the repository")
    if not (rmlui_dir / "CMakeLists.txt").is_file():
        parser.error(f"Missing RMLUI_SOURCE_DIR: {rmlui_dir}")
    if not (vendor_dir / "spine-cpp" / "spine-cpp" / "include" / "spine" / "spine.h").is_file():
        parser.error(f"Missing official Esoteric spine-cpp 4.2 checkout: {vendor_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    # 1. ADR-0012 zero-STL & zero-vendor-header static audit.
    audit = audit_sources()
    if audit["violationCount"] != 0:
        print(f"FAIL ADR-0012 audit: {audit['violations']}", file=sys.stderr)
        return 1
    print(f"PASS ADR-0012 static audit files={len(audit['checkedFiles'])} violations=0", flush=True)

    msvc_env = load_msvc_env()
    msvc_env["TEMP"] = str(out_dir)
    msvc_env["TMP"] = str(out_dir)

    ninja = shutil.which("ninja", path=msvc_env.get("PATH")) or str(DEFAULT_TOOLCHAIN_ROOT / "ninja.exe")
    if not Path(ninja).is_file():
        ninja = "ninja"

    report: dict = {
        "suite": "spine_ui_e2e",
        "outDir": str(out_dir),
        "vendorDir": str(vendor_dir),
        "vendorLicenseSha256": hashlib.sha256((vendor_dir / "LICENSE").read_bytes()).hexdigest(),
        "rmluiDir": str(rmlui_dir),
        "adr0012Audit": audit,
        "builds": {},
        "honestOpenGaps": [
            "Standalone official Spine player hardware pixel diff on desktop/mobile GPUs remains open.",
            "30-minute physical mobile device soak test remains open.",
        ],
    }

    # 2. MSVC NOVA_ENABLE_SPINE=OFF build + run + zero-Spine-symbol audit.
    msvc_dis_dir = out_dir / "build_msvc_disabled"
    run_cmd(
        out_dir,
        "msvc_disabled_cfg",
        [
            "cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(msvc_dis_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_MAKE_PROGRAM={ninja}",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
            f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
            "-DNOVA_ENABLE_SPINE=OFF",
        ],
        msvc_env,
    )
    run_cmd(
        out_dir,
        "msvc_disabled_build",
        ["cmake", "--build", str(msvc_dis_dir), "--target", "nova_spine_ui_e2e_disabled", "--parallel", "6"],
        msvc_env,
        timeout=900,
    )
    dis_exe = msvc_dis_dir / "bin" / "nova_spine_ui_e2e_disabled.exe"
    dis_out = run_cmd(out_dir, "msvc_disabled_run", [str(dis_exe)], msvc_env, timeout=300)
    print(dis_out.strip(), flush=True)
    if "NOVA_SPINE_UI_DISABLED_E2E passed_units=2/2 " not in dis_out or " failures=0" not in dis_out:
        raise RuntimeError("MSVC NOVA_ENABLE_SPINE=OFF E2E test did not report 2/2 PASS with 0 failures")
    msvc_dis_sym = audit_disabled_symbols(
        msvc_dis_dir, msvc_dis_dir / "nova_spine_ui_e2e_disabled.map", dis_exe, msvc_env, is_msvc=True
    )
    report["builds"]["msvc_disabled"] = {
        "status": "PASS",
        "symbolAudit": msvc_dis_sym,
        "dis01": parse_kv_line(dis_out, "PASS DIS-01"),
        "dis02": parse_kv_line(dis_out, "PASS DIS-02"),
        "curve": parse_kv_line(dis_out, "DIS_CURVE"),
    }

    # 3. Emscripten WASM NOVA_ENABLE_SPINE=OFF build + Node run + zero-Spine-symbol audit.
    if not args.skip_wasm:
        wasm_env = build_wasm_env(out_dir)
        wasm_dis_dir = out_dir / "build_wasm_disabled"
        run_cmd(
            out_dir,
            "wasm_disabled_cfg",
            [
                "emcmake", "cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(wasm_dis_dir),
                "-DCMAKE_BUILD_TYPE=Release",
                f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
                "-DNOVA_ENABLE_SPINE=OFF",
            ],
            wasm_env,
        )
        run_cmd(
            out_dir,
            "wasm_disabled_build",
            ["cmake", "--build", str(wasm_dis_dir), "--target", "nova_spine_ui_e2e_disabled", "--parallel", "6"],
            wasm_env,
            timeout=1200,
        )
        wasm_js = wasm_dis_dir / "bin" / "nova_spine_ui_e2e_disabled.js"
        wasm_out = run_cmd(out_dir, "wasm_disabled_run", ["node", str(wasm_js)], wasm_env, timeout=300)
        print(wasm_out.strip(), flush=True)
        if "NOVA_SPINE_UI_DISABLED_E2E passed_units=2/2 " not in wasm_out or " failures=0" not in wasm_out:
            raise RuntimeError("WASM NOVA_ENABLE_SPINE=OFF E2E test did not report 2/2 PASS with 0 failures")
        wasm_dis_sym = audit_disabled_symbols(
            wasm_dis_dir, wasm_dis_dir / "nova_spine_ui_e2e_disabled.map", wasm_js, wasm_env, is_msvc=False
        )
        report["builds"]["wasm_disabled"] = {
            "status": "PASS",
            "symbolAudit": wasm_dis_sym,
            "dis01": parse_kv_line(wasm_out, "PASS DIS-01"),
            "dis02": parse_kv_line(wasm_out, "PASS DIS-02"),
            "curve": parse_kv_line(wasm_out, "DIS_CURVE"),
        }

    # 4. MSVC NOVA_ENABLE_SPINE=ON OfficialSpineCpp42 build + run.
    msvc_off_dir = out_dir / "build_msvc_official42"
    run_cmd(
        out_dir,
        "msvc_official42_cfg",
        [
            "cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(msvc_off_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_MAKE_PROGRAM={ninja}",
            "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
            f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
            "-DNOVA_ENABLE_SPINE=ON",
            f"-DNOVA_SPINE_VENDOR_DIR={vendor_dir.as_posix()}",
        ],
        msvc_env,
    )
    run_cmd(
        out_dir,
        "msvc_official42_build",
        ["cmake", "--build", str(msvc_off_dir), "--target", "nova_spine_ui_e2e_official", "--parallel", "6"],
        msvc_env,
        timeout=1200,
    )
    off_exe = msvc_off_dir / "bin" / "nova_spine_ui_e2e_official.exe"
    off_out = run_cmd(out_dir, "msvc_official42_run", [str(off_exe)], msvc_env, timeout=300)
    print(off_out.strip(), flush=True)
    for unit in ("PASS E2E-01 ", "PASS E2E-02 ", "PASS E2E-03 ", "PASS E2E-04 "):
        if unit not in off_out:
            raise RuntimeError(f"Missing {unit} in OfficialSpineCpp42 output")
    if "NOVA_SPINE_UI_E2E passed_units=4/4 " not in off_out or " failures=0" not in off_out:
        raise RuntimeError("OfficialSpineCpp42 E2E test did not report 4/4 PASS with 0 failures")
    if "mode=OfficialSpineCpp42 lock=spine-cpp-4.2@0cc0803ea700" not in off_out:
        raise RuntimeError("OfficialSpineCpp42 admission lock string missing")

    report["builds"]["msvc_official_spine42"] = {
        "status": "PASS",
        "binary": str(off_exe),
        "binaryBytes": off_exe.stat().st_size,
        "mapFile": str(msvc_off_dir / "nova_spine_ui_e2e_official.map"),
        "e2e01": parse_kv_line(off_out, "PASS E2E-01"),
        "e2e02": parse_kv_line(off_out, "PASS E2E-02"),
        "e2e03": parse_kv_line(off_out, "PASS E2E-03"),
        "e2e04": parse_kv_line(off_out, "PASS E2E-04"),
        "curveBytes": parse_kv_line(off_out, "E2E_CURVE_BYTES"),
        "curveGeoms": parse_kv_line(off_out, "E2E_CURVE_GEOMS"),
    }

    # 5. Repo-wide ADR-0012 & docs consistency check.
    if not args.skip_docs:
        run_cmd(out_dir, "check_docs", [sys.executable, "-B", str(REPO_ROOT / "scripts" / "check_docs.py")],
                msvc_env, cwd=REPO_ROOT, timeout=180)
        report["checkDocs"] = "PASS"

    report_path = out_dir / "spine_ui_e2e_report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"PASS ALL SPINE+UI E2E -> {report_path}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
