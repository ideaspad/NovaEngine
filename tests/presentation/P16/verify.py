#!/usr/bin/env python3
"""Reproducible P16 (Spine 2D Character Bridge, V15 & V06) verification runner.

Runs strictly out-of-tree under --output (default: $env:TEMP/nova-swarm-p16):
  1. ADR-0012 zero-STL container & zero-vendor-header static audit on
     engine/bridges/spine_2d/ and tests/presentation/P16/.
  2. Enabled build (NOVA_ENABLE_SPINE=ON): standalone header purity probe +
     full V15/V06 test suite (clearly reporting MockPrivateBridge vs live official vendor).
  3. Disabled build (NOVA_ENABLE_SPINE=OFF): standalone header purity probe +
     zero-pool / UnsupportedPlatform disabled gate test.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

FORBIDDEN_STL_PATTERNS = [
    re.compile(r"#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|queue|stack|memory|functional|optional|variant|span|array|algorithm|iostream|sstream|fstream|regex|thread|future|chrono)\s*>"),
    re.compile(r"\bstd::(vector|string|string_view|map|unordered_map|set|unordered_set|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|span|array|sort|find|copy|fill)\b"),
]

FORBIDDEN_VENDOR_PATTERN = re.compile(r'#\s*include\s*[<"]\s*spine/')


def audit_sources(repo_root: Path) -> dict:
    targets = [
        repo_root / "engine" / "bridges" / "spine_2d",
        repo_root / "tests" / "presentation" / "P16",
    ]
    checked = []
    violations = []
    for directory in targets:
        for path in sorted(directory.rglob("*")):
            if path.suffix not in (".hpp", ".cpp", ".h"):
                continue
            rel = path.relative_to(repo_root).as_posix()
            checked.append(rel)
            text = path.read_text(encoding="utf-8")
            for idx, line in enumerate(text.splitlines(), start=1):
                for pat in FORBIDDEN_STL_PATTERNS:
                    if pat.search(line):
                        violations.append({"file": rel, "line": idx, "kind": "ADR-0012-STL", "text": line.strip()})
                if FORBIDDEN_VENDOR_PATTERN.search(line):
                    violations.append({"file": rel, "line": idx, "kind": "VENDOR_LEAK", "text": line.strip()})
    return {"checkedFiles": checked, "violationCount": len(violations), "violations": violations}


def find_vcvars64() -> Path:
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    for p in candidates:
        if p.is_file():
            return p
    raise FileNotFoundError("Could not locate vcvars64.bat for MSVC x64 build")


def run_msvc_build(src_dir: Path, build_dir: Path, enable_spine: bool, vendor_dir: Path | None = None) -> dict:
    build_dir.mkdir(parents=True, exist_ok=True)
    vcvars = find_vcvars64()
    flag = "ON" if enable_spine else "OFF"
    test_exe = "nova_p16_spine_tests.exe" if enable_spine else "nova_p16_disabled_gate_tests.exe"
    vendor_arg = f' -DNOVA_SPINE_VENDOR_DIR="{vendor_dir.as_posix()}"' if (enable_spine and vendor_dir is not None) else ' -DNOVA_SPINE_VENDOR_DIR=""'
    bat_path = build_dir / "run_p16_build.bat"
    bat_lines = [
        "@echo off",
        f'call "{vcvars}" >nul',
        "if errorlevel 1 exit /b %errorlevel%",
        f'cmake -S "{src_dir}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_ENABLE_SPINE={flag}{vendor_arg}',
        "if errorlevel 1 exit /b %errorlevel%",
        f'cmake --build "{build_dir}"',
        "if errorlevel 1 exit /b %errorlevel%",
        f'"{build_dir / "bin" / "nova_p16_header_purity_probe.exe"}"',
        "if errorlevel 1 exit /b %errorlevel%",
        f'"{build_dir / "bin" / test_exe}"',
        "exit /b %errorlevel%",
    ]
    bat_path.write_text("\r\n".join(bat_lines) + "\r\n", encoding="utf-8")
    proc = subprocess.run(["cmd", "/c", str(bat_path)], capture_output=True, text=True)
    return {
        "enableSpine": enable_spine,
        "vendorDir": str(vendor_dir) if vendor_dir is not None else "",
        "buildDir": str(build_dir),
        "returncode": proc.returncode,
        "stdout": proc.stdout,
        "stderr": proc.stderr,
    }


def detect_vendor_dir(explicit: Path | None) -> Path | None:
    if explicit is not None:
        return explicit.resolve()
    default_vendor = Path(r"C:\nv41sdk\vendor\spine-runtimes-4.2")
    if (default_vendor / "spine-cpp" / "spine-cpp" / "include" / "spine" / "spine.h").is_file():
        return default_vendor
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify P16 Spine 2D Character Bridge (V15 & V06)")
    default_out = Path(os.environ.get("TEMP", ".")) / "nova-swarm-p16"
    parser.add_argument("--output", type=Path, default=default_out, help="Out-of-tree build & report directory")
    parser.add_argument(
        "--vendor-dir",
        type=Path,
        default=None,
        help="Path to admitted official Esoteric spine-runtimes 4.2 checkout (auto-detects C:/nv41sdk/vendor/spine-runtimes-4.2)",
    )
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[3]
    p16_src = repo_root / "tests" / "presentation" / "P16"
    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    vendor_dir = detect_vendor_dir(args.vendor_dir)

    audit = audit_sources(repo_root)
    if audit["violationCount"] != 0:
        print(f"[P16 AUDIT FAIL] Found {audit['violationCount']} ADR-0012/vendor violations:", file=sys.stderr)
        for v in audit["violations"]:
            print(f"  {v['file']}:{v['line']} [{v['kind']}] {v['text']}", file=sys.stderr)
        return 1
    print(f"[P16 AUDIT PASS] {len(audit['checkedFiles'])} files checked: 0 STL container violations, 0 vendor Spine header leaks.")

    # 1. Official Esoteric spine-cpp 4.2 build & tests (if admitted vendor checkout is present)
    official_res = None
    if vendor_dir is not None:
        print(f"[P16 OFFICIAL] Building & running against admitted official spine-cpp 4.2 at {vendor_dir}")
        official_res = run_msvc_build(p16_src, out_dir / "enabled_official_42", enable_spine=True, vendor_dir=vendor_dir)
        print(official_res["stdout"])
        if official_res["returncode"] != 0:
            print(official_res["stderr"], file=sys.stderr)
            return official_res["returncode"]

    # 2. ContractMock build & tests (NOVA_ENABLE_SPINE=ON without vendor dir)
    print("[P16 MOCK] Building & running ContractMock mode (NOVA_ENABLE_SPINE=ON, no vendor dir)")
    en_res = run_msvc_build(p16_src, out_dir / "enabled_mock", enable_spine=True, vendor_dir=None)
    print(en_res["stdout"])
    if en_res["returncode"] != 0:
        print(en_res["stderr"], file=sys.stderr)
        return en_res["returncode"]

    # 3. Disabled build & tests (NOVA_ENABLE_SPINE=OFF)
    print("[P16 DISABLED] Building & running Disabled gate mode (NOVA_ENABLE_SPINE=OFF)")
    dis_res = run_msvc_build(p16_src, out_dir / "disabled", enable_spine=False, vendor_dir=None)
    print(dis_res["stdout"])
    if dis_res["returncode"] != 0:
        print(dis_res["stderr"], file=sys.stderr)
        return dis_res["returncode"]

    official_ok = official_res is not None and official_res["returncode"] == 0
    report = {
        "package": "P16",
        "runtimeModeVerified": (
            "OfficialSpineCpp42 (spine-cpp-4.2@0cc0803ea700) + MockPrivateBridge + Disabled"
            if official_ok
            else "MockPrivateBridge (P03 ContractMock) + Disabled"
        ),
        "liveOfficialVendorRuntimeVerified": official_ok,
        "liveOfficialVendorStatus": "VERIFIED_PASS" if official_ok else "NOT_PROVIDED",
        "vendorDir": str(vendor_dir) if vendor_dir is not None else "",
        "audit": audit,
        "officialVendor42BuildStatus": "PASS" if official_ok else ("SKIPPED" if vendor_dir is None else "FAIL"),
        "enabledMockBuildStatus": "PASS" if en_res["returncode"] == 0 else "FAIL",
        "disabledBuildStatus": "PASS" if dis_res["returncode"] == 0 else "FAIL",
    }
    report_path = out_dir / "p16_verify_report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"[P16 VERIFY PASS] Report written to {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
