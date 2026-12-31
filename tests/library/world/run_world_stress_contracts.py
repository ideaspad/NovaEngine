"""Live C++20 MSVC/POSIX compiler & ADR-0012 runner for NovaWorld stress contracts.

Compiles `tests/library/world/test_world_stress_contracts.cpp` against the real
`NovaRuntime` (`engine/library/`) and `NovaWorld` (`engine/scene/library/` +
`engine/bridges/scene/`) translation units with strict flags:
  - MSVC: `/std:c++20 /W4 /WX /permissive- /GR- /EHs-c- /utf-8 /fp:precise /D_HAS_EXCEPTIONS=0`
  - Public-header isolation: `test_world_stress_contracts.cpp` is compiled ONLY
    with `engine/library/public` and `engine/scene/library/public` on its include
    path (never internal engine or foundation headers).
  - Dual MSVC execution:
      1. Release (`/O2 /MD`): verifies zero warnings, full stress suite, and
         zero leaked provider objects / resource leases / global `operator new`.
      2. Debug CRT Heap Audit (`/MDd /DNOVA_CRT_LEAK_CHECK=1`): additionally
         runs `_CrtMemCheckpoint` / `_CrtMemDifference` across all 6 stress
         suites to prove zero `malloc`/`free`/`new`/`delete` heap leaks across
         `NovaWorld::Store::heap` and `NovaRuntime`.
  - ADR-0012 zero-STL scan via `scripts/library/check_lib_stl.py`.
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
STL_SCANNER = ROOT / "scripts/library/check_lib_stl.py"
TEST_SOURCE = HERE / "test_world_stress_contracts.cpp"

ENGINE_SOURCES = (
    ROOT / "engine/library/src/runtime.cpp",
    ROOT / "engine/scene/library/src/world.cpp",
    ROOT / "engine/scene/library/src/world_commit.cpp",
    ROOT / "engine/scene/library/src/world_prefab.cpp",
    ROOT / "engine/bridges/scene/world_service.cpp",
    ROOT / "engine/bridges/scene/world_draw.cpp",
)

PUBLIC_INCLUDES = (
    ROOT / "engine/library/public",
    ROOT / "engine/scene/library/public",
)

ENGINE_PRIVATE_INCLUDES = (
    ROOT / "engine/library/src",
    ROOT / "engine/scene/library/src",
    ROOT / "engine/foundation",
)


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def audit_stl() -> dict:
    """Run repo ADR-0012 zero-STL scanner against NovaWorld, NovaRuntime, and tests/library/world."""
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
        "engine/scene/library",
        "--target",
        "engine/bridges/scene",
        "--target",
        "tests/library/world",
        "--json",
    ]
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    if proc.returncode != 0:
        raise RuntimeError(
            f"ADR-0012 zero-STL scan failed (exit {proc.returncode}):\n{proc.stdout}\n{proc.stderr}"
        )
    report = json.loads(proc.stdout)
    scanned = report.get("files_scanned", 0)
    _require(
        report.get("ok") is True and report.get("violation_count", -1) == 0 and scanned >= 15,
        f"unexpected STL scan report: {report}",
    )
    return {
        "scanner": STL_SCANNER.relative_to(ROOT).as_posix(),
        "scannedFiles": scanned,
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
    raise RuntimeError("No supported C++20 host compiler found (VS 2022 cl.exe, clang++, or g++)")


def _run_checked(cmd: list[str], cwd: Path, env: dict[str, str], label: str) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(
            f"{label} failed (exit {proc.returncode}):\nCMD: {cmd}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return proc


def _build_and_run_variant(
    kind: str,
    compiler: str,
    env: dict[str, str],
    work: Path,
    label: str,
    *,
    crt_leak_check: bool,
) -> dict:
    vdir = work / label
    vdir.mkdir(parents=True, exist_ok=True)
    exe_path = vdir / ("test_world_stress_contracts.exe" if os.name == "nt" else "test_world_stress_contracts")

    objs: list[Path] = []
    if kind == "msvc":
        common_flags = [
            "/nologo",
            "/std:c++20",
            "/W4",
            "/WX",
            "/permissive-",
            "/GR-",
            "/EHs-c-",
            "/utf-8",
            "/fp:precise",
            "/D_HAS_EXCEPTIONS=0",
            "/MDd" if crt_leak_check else "/MD",
            "/Od" if crt_leak_check else "/O2",
        ]
        if crt_leak_check:
            common_flags.append("/DNOVA_CRT_LEAK_CHECK=1")

        # Stage 1: compile engine sources with public + engine-private includes
        eng_inc = [f"/I{p}" for p in (*PUBLIC_INCLUDES, *ENGINE_PRIVATE_INCLUDES)]
        for idx, src in enumerate(ENGINE_SOURCES):
            obj = vdir / f"eng_{idx}_{src.stem}.obj"
            _run_checked(
                [compiler, *common_flags, "/c", *eng_inc, str(src), f"/Fo{obj}"],
                vdir,
                env,
                f"{label}:compile:{src.name}",
            )
            objs.append(obj)

        # Stage 2: compile test source with PUBLIC headers ONLY (enforces header isolation!)
        test_inc = [f"/I{p}" for p in PUBLIC_INCLUDES]
        test_obj = vdir / "test_world_stress_contracts.obj"
        _run_checked(
            [compiler, *common_flags, "/c", *test_inc, str(TEST_SOURCE), f"/Fo{test_obj}"],
            vdir,
            env,
            f"{label}:compile:{TEST_SOURCE.name}",
        )
        objs.append(test_obj)

        # Stage 3: link
        _run_checked(
            [compiler, "/nologo", "/MDd" if crt_leak_check else "/MD", *(str(o) for o in objs), f"/Fe{exe_path}"],
            vdir,
            env,
            f"{label}:link",
        )
    else:
        common_flags = [
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            "-fno-rtti",
            "-fno-exceptions",
            "-O2",
        ]
        eng_inc = [f"-I{p}" for p in (*PUBLIC_INCLUDES, *ENGINE_PRIVATE_INCLUDES)]
        for idx, src in enumerate(ENGINE_SOURCES):
            obj = vdir / f"eng_{idx}_{src.stem}.o"
            _run_checked(
                [compiler, *common_flags, "-c", *eng_inc, str(src), "-o", str(obj)],
                vdir,
                env,
                f"{label}:compile:{src.name}",
            )
            objs.append(obj)

        test_inc = [f"-I{p}" for p in PUBLIC_INCLUDES]
        test_obj = vdir / "test_world_stress_contracts.o"
        _run_checked(
            [compiler, *common_flags, "-c", *test_inc, str(TEST_SOURCE), "-o", str(test_obj)],
            vdir,
            env,
            f"{label}:compile:{TEST_SOURCE.name}",
        )
        objs.append(test_obj)

        _run_checked(
            [compiler, *(str(o) for o in objs), "-o", str(exe_path)],
            vdir,
            env,
            f"{label}:link",
        )

    ran = _run_checked([str(exe_path)], vdir, env, f"{label}:run")
    _require("NOVA_WORLD_STRESS_CONTRACTS PASS" in ran.stdout, f"{label}: unexpected stdout:\n{ran.stdout}")
    m_suites = re.search(r"suites=(\d+)", ran.stdout)
    m_assert = re.search(r"assertions=(\d+)", ran.stdout)
    m_new = re.search(r"totalNew=(\d+)", ran.stdout)
    m_crt = re.search(r"crtHeap=(\S+)", ran.stdout)
    suites = int(m_suites.group(1)) if m_suites else 0
    assertions = int(m_assert.group(1)) if m_assert else 0
    total_new = int(m_new.group(1)) if m_new else 0
    crt_heap = m_crt.group(1) if m_crt else "unknown"
    _require(suites == 6 and assertions > 0, f"{label}: invalid summary counts in {ran.stdout!r}")
    if crt_leak_check:
        _require(crt_heap == "verified_zero_diff", f"{label}: expected verified_zero_diff, got {crt_heap!r}")
    return {
        "variant": label,
        "suites": suites,
        "assertions": assertions,
        "totalNew": total_new,
        "crtHeap": crt_heap,
        "output": ran.stdout.strip(),
    }


def run_all() -> dict:
    for src in (*ENGINE_SOURCES, TEST_SOURCE):
        _require(src.is_file(), f"missing source file: {src}")
    stl = audit_stl()
    with tempfile.TemporaryDirectory(prefix="nova_world_stress_") as tmp:
        work = Path(tmp)
        kind, compiler, env = _discover_compiler(work)
        runs = [_build_and_run_variant(kind, compiler, env, work, "release", crt_leak_check=False)]
        if kind == "msvc":
            runs.append(_build_and_run_variant(kind, compiler, env, work, "debug_crt_leak", crt_leak_check=True))
    return {
        "schema": "nova.library.world.stress_contracts.v1",
        "ok": True,
        "compiler": kind,
        "publicHeaderIsolation": True,
        "stl": stl,
        "runs": runs,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit canonical JSON report")
    args = parser.parse_args(argv)
    try:
        report = run_all()
    except Exception as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}, sort_keys=True))
        else:
            print(f"FAIL NovaWorld stress contracts: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        summary = ", ".join(
            f"{r['variant']}(suites={r['suites']},assertions={r['assertions']},crtHeap={r['crtHeap']})"
            for r in report["runs"]
        )
        print(
            f"OK NovaWorld stress contracts | compiler={report['compiler']} | "
            f"stlViolations={report['stl']['violations']} (scanned={report['stl']['scannedFiles']}) | "
            f"publicHeaderIsolation=true | {summary}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
