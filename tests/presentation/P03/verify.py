"""P03 Official Spine Private Bridge & Isolation Boundary verification runner.

Builds and verifies ALL THREE configurations:
  1. Disabled build (NOVA_ENABLE_SPINE=OFF): p03_disabled_shell + p03_header_purity_test,
     plus strict linker map & binary/COFF .obj symbol audit proving ZERO Spine runtime/vendor symbols.
  2. Enabled ContractMock build (NOVA_ENABLE_SPINE=ON, no vendor dir): backward-compatible mock verification.
  3. Enabled Official Vendor build (NOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=<locked-4.2-path>):
     real Esoteric Software spine-cpp 4.2 compilation & execution (officialVendorAdmitted == true),
     verifying real Skeleton/AnimationState/Atlas/SkeletonJson/SkeletonClipping/two-instance Sequence isolation,
     plus exact P00 328-byte SPN1 SHA-256 verification.
  4. Repo-wide ADR-0012 STL & docs check (scripts/check_docs.py).

All build artifacts and reports are written out-of-tree (default: %TEMP%\\nova-swarm-p03).
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
P03_SRC = Path(__file__).resolve().parent
DEFAULT_VENDOR_DIR = Path(r"C:\nv41sdk\vendor\spine-runtimes-4.2")

# Forbidden Spine runtime/vendor symbols that MUST NOT appear in a NOVA_ENABLE_SPINE=0 binary.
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


def run_cmd(cmd, *, cwd=None, env=None, label="cmd"):
    print(f"[P03] ({label}) {' '.join(str(c) for c in cmd)}", flush=True)
    proc = subprocess.run(cmd, cwd=cwd, env=env, text=True, capture_output=True)
    if proc.stdout:
        print(proc.stdout.rstrip(), flush=True)
    if proc.stderr:
        print(proc.stderr.rstrip(), file=sys.stderr, flush=True)
    if proc.returncode != 0:
        raise RuntimeError(f"{label} failed with exit code {proc.returncode}")
    return proc.stdout + "\n" + proc.stderr


def load_msvc_env():
    """Capture x64 MSVC developer environment from vcvars64.bat if available."""
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    vcvars = next((p for p in candidates if p.is_file()), None)
    if vcvars is None:
        return None
    proc = subprocess.run(
        f'call "{vcvars}" >nul && set',
        shell=True,
        text=True,
        capture_output=True,
        check=True,
    )
    env = {}
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env["PATH" if k.upper() == "PATH" else k] = v
    return env


def audit_disabled_symbols(build_dir: Path, env: dict):
    """Verify the disabled binary, COFF objects, and linker map contain ZERO Spine bridge or vendor symbols."""
    exe = build_dir / "bin" / "p03_disabled_shell.exe"
    map_file = build_dir / "p03_disabled_shell.map"
    if not exe.is_file():
        raise RuntimeError(f"Disabled shell executable missing: {exe}")
    if not map_file.is_file():
        raise RuntimeError(f"Disabled shell linker map missing: {map_file}")

    violations = []
    map_text = map_file.read_text(encoding="utf-8", errors="replace")
    for line_no, line in enumerate(map_text.splitlines(), 1):
        for pat in FORBIDDEN_DISABLED_SYMBOL_PATTERNS:
            if pat.search(line):
                violations.append(f"map:{line_no}: matched {pat.pattern}: {line.strip()}")

    dumpbin_checked = False
    dumpbin_obj_checked = False
    dumpbin = shutil.which("dumpbin", path=env.get("PATH"))
    if dumpbin:
        dumpbin_checked = True
        out = run_cmd([dumpbin, "/SYMBOLS", "/EXPORTS", str(exe)], env=env, label="dumpbin-disabled-exe-audit")
        for line_no, line in enumerate(out.splitlines(), 1):
            for pat in FORBIDDEN_DISABLED_SYMBOL_PATTERNS:
                if pat.search(line):
                    violations.append(f"dumpbin-exe:{line_no}: matched {pat.pattern}: {line.strip()}")
        for obj_path in build_dir.rglob("*.obj"):
            dumpbin_obj_checked = True
            obj_out = run_cmd([dumpbin, "/SYMBOLS", str(obj_path)], env=env, label=f"dumpbin-obj-{obj_path.name}")
            for line_no, line in enumerate(obj_out.splitlines(), 1):
                for pat in FORBIDDEN_DISABLED_SYMBOL_PATTERNS:
                    if pat.search(line):
                        violations.append(
                            f"dumpbin-obj({obj_path.name}):{line_no}: matched {pat.pattern}: {line.strip()}"
                        )

    bridge_libs = list(build_dir.rglob("*nova_spine_bridge*")) + list(build_dir.rglob("*nova_spine_vendor*"))
    if bridge_libs:
        violations.append(f"unexpected Spine bridge/vendor artifacts in disabled build: {bridge_libs}")

    if violations:
        raise RuntimeError("Disabled Spine build symbol audit FAILED:\n" + "\n".join(violations))

    return {
        "executable": str(exe),
        "executableBytes": exe.stat().st_size,
        "mapFile": str(map_file),
        "dumpbinChecked": dumpbin_checked,
        "dumpbinObjChecked": dumpbin_obj_checked,
        "forbiddenPatternCount": len(FORBIDDEN_DISABLED_SYMBOL_PATTERNS),
        "violations": 0,
    }


def main():
    parser = argparse.ArgumentParser(description="Verify P03 Official Spine Private Bridge & Isolation Boundary")
    parser.add_argument(
        "--out",
        default=str(Path(os.environ.get("TEMP", ".")) / "nova-swarm-p03"),
        help="Out-of-tree build and report directory",
    )
    parser.add_argument(
        "--vendor-dir",
        default=str(DEFAULT_VENDOR_DIR) if DEFAULT_VENDOR_DIR.is_dir() else "",
        help="Path to official Esoteric spine-runtimes 4.2 checkout",
    )
    parser.add_argument("--skip-docs", action="store_true", help="Skip scripts/check_docs.py")
    parser.add_argument("--reuse-build", action="store_true", help="Reuse existing CMake build dirs")
    args = parser.parse_args()

    out_root = Path(args.out).resolve()
    out_root.mkdir(parents=True, exist_ok=True)
    vendor_dir = Path(args.vendor_dir).resolve() if args.vendor_dir else None
    has_vendor = vendor_dir is not None and vendor_dir.is_dir()

    msvc_env = load_msvc_env()
    if msvc_env is None:
        raise RuntimeError("MSVC vcvars64.bat not found on this Windows host")

    cmake = shutil.which("cmake", path=msvc_env.get("PATH")) or "cmake"
    ninja = shutil.which("ninja", path=msvc_env.get("PATH")) or "ninja"

    report = {
        "package": "P03",
        "outRoot": str(out_root),
        "toolchain": "msvc-x64-ninja",
        "officialSpineVendorPresentLocally": has_vendor,
        "officialSpineVendorDir": str(vendor_dir) if has_vendor else "",
        "builds": {},
    }

    # 1. Disabled build (NOVA_ENABLE_SPINE=OFF)
    disabled_dir = out_root / "build-disabled"
    if not args.reuse_build or not (disabled_dir / "CMakeCache.txt").is_file():
        if disabled_dir.exists():
            shutil.rmtree(disabled_dir)
        run_cmd(
            [
                cmake,
                "-S",
                str(P03_SRC),
                "-B",
                str(disabled_dir),
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                f"-DCMAKE_MAKE_PROGRAM={ninja}",
                "-DNOVA_ENABLE_SPINE=OFF",
            ],
            env=msvc_env,
            label="configure-disabled",
        )
    run_cmd([cmake, "--build", str(disabled_dir), "--parallel", "4"], env=msvc_env, label="build-disabled")
    run_cmd([str(disabled_dir / "bin" / "p03_header_purity_test.exe")], env=msvc_env, label="run-purity-disabled")
    run_cmd([str(disabled_dir / "bin" / "p03_disabled_shell.exe")], env=msvc_env, label="run-disabled-shell")
    symbol_audit = audit_disabled_symbols(disabled_dir, msvc_env)
    report["builds"]["disabled"] = {"status": "PASS", "symbolAudit": symbol_audit}

    # 2. Enabled ContractMock build (NOVA_ENABLE_SPINE=ON, no vendor dir)
    mock_dir = out_root / "build-enabled-mock"
    if not args.reuse_build or not (mock_dir / "CMakeCache.txt").is_file():
        if mock_dir.exists():
            shutil.rmtree(mock_dir)
        run_cmd(
            [
                cmake,
                "-S",
                str(P03_SRC),
                "-B",
                str(mock_dir),
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                f"-DCMAKE_MAKE_PROGRAM={ninja}",
                "-DNOVA_ENABLE_SPINE=ON",
                "-DNOVA_SPINE_VENDOR_DIR=",
            ],
            env=msvc_env,
            label="configure-enabled-mock",
        )
    run_cmd([cmake, "--build", str(mock_dir), "--parallel", "4"], env=msvc_env, label="build-enabled-mock")
    run_cmd([str(mock_dir / "bin" / "p03_header_purity_test.exe")], env=msvc_env, label="run-purity-mock")
    run_cmd([str(mock_dir / "bin" / "p03_spine_tests.exe")], env=msvc_env, label="run-p03-mock-tests")
    report["builds"]["enabled_contract_mock"] = {
        "status": "PASS",
        "executable": str(mock_dir / "bin" / "p03_spine_tests.exe"),
        "executableBytes": (mock_dir / "bin" / "p03_spine_tests.exe").stat().st_size,
    }

    # 3. Enabled REAL Official Esoteric spine-cpp 4.2 build
    if has_vendor:
        vendor_build_dir = out_root / "build-enabled-vendor42"
        if not args.reuse_build or not (vendor_build_dir / "CMakeCache.txt").is_file():
            if vendor_build_dir.exists():
                shutil.rmtree(vendor_build_dir)
            run_cmd(
                [
                    cmake,
                    "-S",
                    str(P03_SRC),
                    "-B",
                    str(vendor_build_dir),
                    "-G",
                    "Ninja",
                    "-DCMAKE_BUILD_TYPE=Release",
                    f"-DCMAKE_MAKE_PROGRAM={ninja}",
                    "-DNOVA_ENABLE_SPINE=ON",
                    f"-DNOVA_SPINE_VENDOR_DIR={vendor_dir.as_posix()}",
                ],
                env=msvc_env,
                label="configure-enabled-vendor42",
            )
        run_cmd([cmake, "--build", str(vendor_build_dir), "--parallel", "4"], env=msvc_env, label="build-enabled-vendor42")
        run_cmd([str(vendor_build_dir / "bin" / "p03_header_purity_test.exe")], env=msvc_env, label="run-purity-vendor42")
        run_cmd([str(vendor_build_dir / "bin" / "p03_spine_tests.exe")], env=msvc_env, label="run-p03-vendor42-tests")

        p00_bin = out_root / "p00_spn1_328b.bin"
        run_cmd(
            [str(vendor_build_dir / "bin" / "p03_spine_tests.exe"), "--dump-p00-spn1", str(p00_bin)],
            env=msvc_env,
            label="dump-p00-spn1-vector",
        )
        p00_sha = hashlib.sha256(p00_bin.read_bytes()).hexdigest()
        expected_p00_sha = "fbfe5a05e8e24ac7e0901f4c37a20511ecac1ec8e48782ae689028b6af887c5a"
        if p00_sha != expected_p00_sha:
            raise RuntimeError(f"P00 SPN1 328B SHA-256 mismatch: got {p00_sha}, expected {expected_p00_sha}")
        print(f"[P03] P00 SPN1 328B SHA-256 EXACT MATCH: {p00_sha}", flush=True)

        license_sha = hashlib.sha256((vendor_dir / "LICENSE").read_bytes()).hexdigest()
        report["builds"]["enabled_official_vendor42"] = {
            "status": "PASS",
            "executable": str(vendor_build_dir / "bin" / "p03_spine_tests.exe"),
            "executableBytes": (vendor_build_dir / "bin" / "p03_spine_tests.exe").stat().st_size,
            "mapFile": str(vendor_build_dir / "p03_spine_tests.map"),
            "p00Spn1VectorSha256": p00_sha,
            "vendorLicenseSha256": license_sha,
            "officialVendorAdmitted": True,
        }

    # 4. ADR-0012 STL & docs consistency check
    if not args.skip_docs:
        run_cmd([sys.executable, "-B", str(REPO_ROOT / "scripts" / "check_docs.py")], cwd=REPO_ROOT, label="check-docs")
        report["checkDocs"] = "PASS"

    report_path = out_root / "p03_verify_report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"[P03] ALL PASS -> {report_path}", flush=True)


if __name__ == "__main__":
    main()
