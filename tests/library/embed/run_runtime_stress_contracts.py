"""Live-compiled C++20 stress & negative contract runner for NovaRuntime (engine/library/).

Audits engine/library/ and tests/library/embed/ with scripts/library/check_lib_stl.py
(ADR-0012 zero-STL compliance), then compiles engine/library/src/runtime.cpp and
tests/library/embed/test_runtime_stress_contracts.cpp live under strict MSVC C++20 flags
(`/std:c++20 /W4 /WX /permissive- /GR- /EHs-c-`, or POSIX `-std=c++20 -Wall -Wextra
-Wpedantic -Werror -fno-rtti -fno-exceptions`) into a temporary out-of-repo directory,
executes the binary, and validates zero memory leaks and zero leaked runtime slots.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

RUNTIME_PUBLIC = ROOT / "engine" / "library" / "public"
RUNTIME_SRC_DIR = ROOT / "engine" / "library" / "src"
RUNTIME_CPP = RUNTIME_SRC_DIR / "runtime.cpp"
TEST_CPP = HERE / "test_runtime_stress_contracts.cpp"
STL_SCANNER = ROOT / "scripts" / "library" / "check_lib_stl.py"


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def audit_stl() -> dict:
    """Run the repo ADR-0012 zero-STL scanner against engine/library and tests/library/embed."""
    _require(STL_SCANNER.is_file(), f"missing ADR-0012 scanner: {STL_SCANNER}")
    cmd = [
        sys.executable,
        "-B",
        str(STL_SCANNER),
        "--root",
        str(ROOT),
        "--target",
        "engine/library",
        "--target",
        "tests/library/embed",
        "--json",
    ]
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    if proc.returncode != 0:
        raise RuntimeError(
            f"ADR-0012 zero-STL scan failed (exit {proc.returncode}):\n{proc.stdout}\n{proc.stderr}"
        )
    report = json.loads(proc.stdout)
    _require(
        report.get("ok") is True and report.get("violation_count", -1) == 0,
        f"unexpected STL scan report: {report}",
    )
    return {
        "scanner": STL_SCANNER.relative_to(ROOT).as_posix(),
        "filesScanned": report.get("files_scanned", 0),
        "violations": report.get("violation_count", 0),
    }


def _discover_msvc_env(work: Path) -> tuple[str, dict[str, str]] | None:
    if os.name != "nt":
        return None
    # An initialized x64 developer shell can supply an unregistered Build Tools install.
    if os.environ.get("INCLUDE") and os.environ.get("LIB"):
        compiler = shutil.which("cl.exe")
        if compiler and shutil.which("link.exe"):
            return compiler, dict(os.environ, VSLANG="1033")
    pf86 = os.environ.get("ProgramFiles(x86)")
    if not pf86:
        return None
    vswhere = Path(pf86) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not vswhere.is_file():
        return None
    vs = subprocess.check_output(
        [
            str(vswhere),
            "-latest",
            "-products",
            "*",
            "-version",
            "[17,18)",
            "-utf8",
            "-requires",
            "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property",
            "installationPath",
        ],
        encoding="utf-8",
    ).strip()
    if not vs:
        return None
    vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    if not vcvars.is_file():
        return None
    env = os.environ.copy()
    env["NOVA_VCVARS"] = str(vcvars)
    env["VSLANG"] = "1033"
    out = subprocess.check_output(
        f'"{env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
        cwd=work,
        env=env,
        encoding="utf-16-le",
    )
    for line in out.splitlines():
        name, _, value = line.partition("=")
        if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
            env[name.upper()] = value
    cl = shutil.which("cl.exe", path=env.get("PATH"))
    if not cl:
        return None
    return cl, env


def _discover_compiler(work: Path) -> tuple[str, str, dict[str, str]]:
    msvc = _discover_msvc_env(work)
    if msvc is not None:
        return "msvc", msvc[0], msvc[1]
    for candidate in ("clang++", "g++"):
        exe = shutil.which(candidate)
        if exe:
            return "posix", exe, os.environ.copy()
    raise RuntimeError("No supported C++20 compiler found (VS 2022 cl.exe, clang++, or g++)")


def compile_and_run() -> dict:
    for required in (RUNTIME_CPP, TEST_CPP, RUNTIME_PUBLIC / "nova/runtime.hpp", RUNTIME_PUBLIC / "nova/frame.hpp"):
        _require(required.is_file(), f"missing required source file: {required}")

    stl_report = audit_stl()

    with tempfile.TemporaryDirectory(prefix="nova_runtime_stress_") as tmp:
        work = Path(tmp)
        kind, compiler, env = _discover_compiler(work)
        exe = work / ("runtime_stress_contracts.exe" if os.name == "nt" else "runtime_stress_contracts")

        if kind == "msvc":
            flags = [
                "/nologo",
                "/std:c++20",
                "/W4",
                "/WX",
                "/permissive-",
                "/GR-",
                "/EHs-c-",
                "/utf-8",
                "/D_HAS_EXCEPTIONS=0",
                "/DNOVA_RUNTIME_TESTS=1",
                f"/I{RUNTIME_PUBLIC}",
                f"/I{RUNTIME_SRC_DIR}",
            ]
            cmd = [
                compiler,
                *flags,
                str(RUNTIME_CPP),
                str(TEST_CPP),
                f"/Fo{work}\\",
                f"/Fe{exe}",
            ]
        else:
            flags = [
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-Werror",
                "-fno-rtti",
                "-fno-exceptions",
                "-pthread",
                "-DNOVA_RUNTIME_TESTS=1",
                f"-I{RUNTIME_PUBLIC}",
                f"-I{RUNTIME_SRC_DIR}",
            ]
            cmd = [compiler, *flags, str(RUNTIME_CPP), str(TEST_CPP), "-o", str(exe)]

        compiled = subprocess.run(
            cmd,
            cwd=work,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        if compiled.returncode != 0:
            raise RuntimeError(
                f"C++20 compilation failed (exit {compiled.returncode}):\n"
                f"CMD: {cmd}\nSTDOUT:\n{compiled.stdout}\nSTDERR:\n{compiled.stderr}"
            )

        ran = subprocess.run(
            [str(exe)],
            cwd=work,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        if ran.returncode != 0 or "NOVA_RUNTIME_STRESS_CONTRACTS PASS" not in ran.stdout:
            raise RuntimeError(
                f"Runtime stress contract binary failed (exit {ran.returncode}):\n"
                f"STDOUT:\n{ran.stdout}\nSTDERR:\n{ran.stderr}"
            )

        metrics: dict[str, int] = {}
        for key in ("tests", "assertions", "reservations", "liveSlots", "liveAllocs", "liveBytes", "runtimeHeapAllocs"):
            m = re.search(rf"\b{key}=(\d+)\b", ran.stdout)
            _require(m is not None, f"missing metric '{key}' in output: {ran.stdout!r}")
            metrics[key] = int(m.group(1))

        _require(metrics["tests"] >= 6, f"expected >= 6 test groups, got {metrics['tests']}")
        _require(metrics["assertions"] > 0, f"expected positive assertion count, got {metrics['assertions']}")
        _require(metrics["liveSlots"] == 0, f"runtime slot leak detected: {metrics}")
        _require(metrics["liveAllocs"] == 0 and metrics["liveBytes"] == 0, f"memory leak detected: {metrics}")
        _require(metrics["runtimeHeapAllocs"] == 0, f"unexpected NovaRuntime heap allocation: {metrics}")

    return {
        "schema": "nova.runtime.stress_contracts.v1",
        "compilerKind": kind,
        "compiler": compiler,
        "flags": flags,
        "stlAudit": stl_report,
        "metrics": metrics,
        "output": ran.stdout.strip(),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="emit deterministic JSON report")
    args = parser.parse_args(argv)
    try:
        report = compile_and_run()
    except Exception as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}, sort_keys=True), file=sys.stderr)
        else:
            print(f"FAIL: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps({"ok": True, **report}, indent=2, sort_keys=True))
    else:
        m = report["metrics"]
        print(
            f"OK NovaRuntime stress contracts | compiler={report['compilerKind']} | "
            f"tests={m['tests']} assertions={m['assertions']} reservations={m['reservations']} | "
            f"liveSlots={m['liveSlots']} liveAllocs={m['liveAllocs']} liveBytes={m['liveBytes']} "
            f"runtimeHeapAllocs={m['runtimeHeapAllocs']} | stlViolations={report['stlAudit']['violations']}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
