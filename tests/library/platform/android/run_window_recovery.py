"""Exercise Android window replacement with real CPU readers and a simulated RHI.

Run from the repository root with Python 3.11+ and a host C++20 compiler.
No Android SDK, window, GPU or device is required. Results cover CPU contracts.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

if __package__:
    from .run_host_contracts import _compile, _discover_compiler
else:
    from run_host_contracts import _compile, _discover_compiler

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
ENGINE = ROOT / "engine"
ASSETS = ENGINE / "asset/library"
GRAPHICS = ENGINE / "rendering/library"
FIXTURE = HERE / "fixtures/window_recovery"
TEST = HERE / "test_window_recovery.cpp"
SOURCES = [
    TEST,
    ENGINE / "library/src/runtime.cpp",
    *(ASSETS / "src" / name for name in (
        "resources.cpp", "residency.cpp", "batches.cpp", "texture_port.cpp", "retired.cpp",
    )),
    *(GRAPHICS / "src" / name for name in (
        "graphics.cpp", "retire.cpp", "images.cpp", "packet.cpp", "vertices.cpp",
    )),
]
INCLUDES = [
    FIXTURE,
    GRAPHICS / "src",
    ASSETS / "src",
    ENGINE / "asset",
    ENGINE / "foundation",
    ENGINE / "library/public",
    ENGINE / "scene/library/public",
    ASSETS / "public",
    GRAPHICS / "public",
]


def _audit_fixture() -> dict:
    paths = (TEST, FIXTURE / "rhi.hpp")
    command = [sys.executable, "-B", str(ROOT / "scripts/library/check_lib_stl.py"), "--json", "--root", str(ROOT)]
    for path in paths:
        command.extend(("--target", path.relative_to(ROOT).as_posix()))
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        raise RuntimeError(f"STL audit failed\n{result.stdout}\n{result.stderr}")
    audit = json.loads(result.stdout)
    if not audit.get("ok") or audit.get("files_scanned") != len(paths) or audit.get("violation_count") != 0:
        raise RuntimeError(f"Incomplete STL audit {audit}")
    return {"filesChecked": len(paths), "violations": 0}


def run_window_recovery() -> dict:
    stl = _audit_fixture()
    variants = {}
    with tempfile.TemporaryDirectory(prefix="nova_window_recovery_") as temp:
        work = Path(temp)
        kind, compiler, env = _discover_compiler(work)
        for label, flags in (("gles3", ["NOVA_BACKEND_GLES3=1"]), ("vulkan", ["NOVA_BACKEND_VULKAN=1"]),
                             ("desktop", [])):
            exe = work / (label + (".exe" if os.name == "nt" else ""))
            _compile(
                kind, compiler, env,
                sources=SOURCES, includes=INCLUDES,
                defines=["NOVA_WINDOW_RECOVERY_TEST=1", "NOVA_SHIPPING=0", *flags],
                out_exe=exe, obj_dir=work / f"obj-{label}",
            )
            result = subprocess.run([str(exe)], cwd=work, env=env, capture_output=True, text=True, timeout=30)
            match = re.fullmatch(r"window_recovery checks=([1-9]\d*)", result.stdout.strip())
            if result.returncode or not match:
                raise RuntimeError(f"{label} failed ({result.returncode})\n{result.stdout}\n{result.stderr}")
            variants[label] = int(match.group(1))
    return {
        "status": "PASSED",
        "scope": "CPU lifecycle and reader contracts with a simulated RHI",
        "compiler": {"kind": kind, "executable": compiler},
        "stlAudit": stl,
        "variants": variants,
        "totalAssertions": sum(variants.values()),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Print a machine-readable report")
    args = parser.parse_args()
    report = run_window_recovery()
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(f"Window recovery CPU contracts passed ({report['totalAssertions']} checks)")
        for label, checks in report["variants"].items():
            print(f"  {label}  {checks}")


if __name__ == "__main__":
    main()
