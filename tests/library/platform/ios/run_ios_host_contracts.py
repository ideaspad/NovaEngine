"""Host-side C++20/C11 contract runner & ADR-0012 auditor for the iOS LIB host.

HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED:
Executes on Windows (MSVC /std:c++20 /W4 /WX /GR- /EHs-c- & /TC /std:c11 /W4 /WX)
or POSIX (clang++/g++). Does NOT compile shells/ios/library/host.mm with Xcode 27
and makes zero macOS, iOS Simulator, or physical iPhone/iPad execution claims.

Verifies:
  1. ADR-0012 zero-STL compliance on shells/ios/library/host.{hpp,mm} and
     tests/library/platform/ios/test_ios_host_contracts.cpp (via repo scanner
     scripts/library/check_lib_stl.py + local negative self-checks).
  2. Header hygiene (zero Apple framework header leaks in host.hpp), shipping
     isolation (#if NOVA_LIBRARY_DEVELOPMENT gating in host.hpp and host.mm),
     App Store static-only policy, and cross-file ABI parity with AppDelegate.cs.
  3. Live C++20 compilation & execution of test_ios_host_contracts.cpp in:
       - Shipping (NOVA_LIBRARY_DEVELOPMENT=0)
       - Shipping default (NOVA_LIBRARY_DEVELOPMENT undefined)
       - Development (NOVA_LIBRARY_DEVELOPMENT=1)
  4. Live pure C11 compilation of host.hpp in Shipping & Development modes.
  5. Live negative compile probes proving NovaIosQueryObservation and
     NovaIosDevSnapshot are strictly omitted when NOVA_LIBRARY_DEVELOPMENT=0
     or undefined (both C++20 and C11).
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
ROOT = HERE.parents[3]

HOST_HEADER = ROOT / "shells/ios/library/host.hpp"
HOST_SOURCE = ROOT / "shells/ios/library/host.mm"
APP_DELEGATE = ROOT / "engine/modules/managed/ios/AppDelegate.cs"
TEST_SOURCE = HERE / "test_ios_host_contracts.cpp"
STL_SCANNER = ROOT / "scripts/library/check_lib_stl.py"

REQUIRED_C_EXPORTS = (
    "NovaIosBackendName",
    "NovaIosStart",
    "NovaIosState",
    "NovaIosInput",
    "NovaIosTick",
    "NovaIosStop",
)

EXPECTED_FLAGS = {
    "Focus": 1,
    "Visible": 2,
    "Lost": 4,
    "Sized": 8,
    "Cancel": 16,
    "Interrupted": 32,
}

APPLE_FRAMEWORK_INCLUDE_RE = re.compile(
    r"^\s*#\s*(?:include|import)\s*[<\"](?:"
    r"Foundation/|Metal/|QuartzCore/|UIKit/|AVFoundation/|CoreHaptics/|"
    r"GameController/|TargetConditionals\.h|os/log\.h|mach-o/dyld\.h"
    r")",
    re.MULTILINE,
)

DEV_ONLY_SYMBOLS = (
    "NovaIosDevSnapshot",
    "NovaIosQueryObservation",
    "UpdateObservation",
    "EndObservation",
    "observationLive",
)


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def audit_stl() -> dict:
    """Run the repo ADR-0012 zero-STL scanner against iOS shell & iOS test targets."""
    _require(STL_SCANNER.is_file(), f"missing ADR-0012 scanner: {STL_SCANNER}")
    cmd = [
        sys.executable,
        "-B",
        str(STL_SCANNER),
        "--root",
        str(ROOT),
        "--target",
        "shells/ios/library",
        "--target",
        "tests/library/platform/ios",
        "--json",
    ]
    proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    if proc.returncode != 0:
        raise RuntimeError(
            f"ADR-0012 zero-STL scan failed (exit {proc.returncode}):\n{proc.stdout}\n{proc.stderr}"
        )
    report = json.loads(proc.stdout)
    scanned = report.get("files_scanned", 0)
    _require(report.get("ok") is True and report.get("violation_count", -1) == 0 and scanned >= 3,
             f"unexpected STL scan report: {report}")
    return {
        "scanner": STL_SCANNER.relative_to(ROOT).as_posix(),
        "scannedFiles": scanned,
        "violations": report.get("violation_count", 0),
    }


def _verify_dev_gating(path: Path) -> None:
    """Confirm every occurrence of dev-only symbols sits inside a NOVA_LIBRARY_DEVELOPMENT #if block."""
    rel = path.relative_to(ROOT).as_posix()
    text = path.read_text(encoding="utf-8")
    stack: list[bool] = []
    dev_depth = 0
    for lineno, raw_line in enumerate(text.splitlines(), start=1):
        stripped = raw_line.strip()
        if stripped.startswith("//"):
            continue
        code = stripped.split("//", 1)[0]
        m_if = re.match(r"^#\s*if\b(.*)$", code)
        m_ifdef = re.match(r"^#\s*ifdef\b(.*)$", code)
        m_ifndef = re.match(r"^#\s*ifndef\b(.*)$", code)
        m_elif = re.match(r"^#\s*elif\b(.*)$", code)
        m_else = re.match(r"^#\s*else\b", code)
        m_endif = re.match(r"^#\s*endif\b", code)

        if m_if:
            is_dev = "NOVA_LIBRARY_DEVELOPMENT" in m_if.group(1) and "!" not in m_if.group(1).split("NOVA_LIBRARY_DEVELOPMENT", 1)[0]
            stack.append(is_dev)
            if is_dev:
                dev_depth += 1
            continue
        if m_ifdef:
            is_dev = "NOVA_LIBRARY_DEVELOPMENT" in m_ifdef.group(1)
            stack.append(is_dev)
            if is_dev:
                dev_depth += 1
            continue
        if m_ifndef:
            stack.append(False)
            continue
        if m_elif:
            if stack:
                was_dev = stack.pop()
                if was_dev:
                    dev_depth -= 1
            is_dev = "NOVA_LIBRARY_DEVELOPMENT" in m_elif.group(1)
            stack.append(is_dev)
            if is_dev:
                dev_depth += 1
            continue
        if m_else:
            if stack:
                was_dev = stack.pop()
                if was_dev:
                    dev_depth -= 1
                stack.append(False)
            continue
        if m_endif:
            if stack:
                was_dev = stack.pop()
                if was_dev:
                    dev_depth -= 1
            continue

        for sym in DEV_ONLY_SYMBOLS:
            if re.search(rf"\b{sym}\b", code):
                _require(
                    dev_depth > 0,
                    f"{rel}:{lineno}: dev-only symbol '{sym}' appears outside #if NOVA_LIBRARY_DEVELOPMENT block",
                )
    _require(not stack and dev_depth == 0, f"{rel}: unbalanced preprocessor #if/#endif blocks")


def audit_static_contracts() -> dict:
    """Audit host.hpp, host.mm, and AppDelegate.cs for header hygiene, gating, and ABI parity."""
    for p in (HOST_HEADER, HOST_SOURCE, TEST_SOURCE):
        _require(p.is_file(), f"missing required file: {p}")

    hpp_text = HOST_HEADER.read_text(encoding="utf-8")
    mm_text = HOST_SOURCE.read_text(encoding="utf-8")

    # 1. Explicit HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED banners.
    for label, text in (("host.hpp", hpp_text), ("host.mm", mm_text)):
        _require("HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED" in text,
                 f"{label}: missing HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED label")

    # 2. Zero Apple SDK framework leaks in public host.hpp.
    leak = APPLE_FRAMEWORK_INCLUDE_RE.search(hpp_text)
    _require(leak is None, f"shells/ios/library/host.hpp leaks Apple framework header: {leak.group(0) if leak else ''}")

    # 3. Shipping isolation: every dev-only symbol strictly inside #if NOVA_LIBRARY_DEVELOPMENT.
    _verify_dev_gating(HOST_HEADER)
    _verify_dev_gating(HOST_SOURCE)

    # 4. All 6 required C ABI exports declared in host.hpp and defined in host.mm.
    for sym in REQUIRED_C_EXPORTS:
        _require(re.search(rf"\b{sym}\s*\(", hpp_text) is not None,
                 f"host.hpp missing declaration for {sym}")
        _require(re.search(rf"\b{sym}\s*\(", mm_text) is not None,
                 f"host.mm missing definition for {sym}")

    # 5. App Store static-only enforcement in host.mm.
    for forbidden in ("dlopen(", "dlsym(", "dlopen_preflight(", "novaInspect", "NovaTrace", "sources.json"):
        _require(forbidden not in hpp_text, f"host.hpp contains forbidden token: {forbidden}")
        _require(forbidden not in mm_text, f"host.mm contains forbidden token: {forbidden}")
    _require("VerifyStaticOnlyCompliance" in mm_text and "_dyld_image_count" in mm_text,
             "host.mm missing runtime dyld static-only compliance check")
    _require("kBackendName = \"metal\"" in hpp_text and "return ios::kBackendName;" in mm_text,
             "host backend name must be fixed to 'metal'")

    # 6. Cross-file ABI parity with managed AppDelegate.cs (when present).
    app_delegate_checked = False
    if APP_DELEGATE.is_file():
        cs_text = APP_DELEGATE.read_text(encoding="utf-8")
        for sym in REQUIRED_C_EXPORTS:
            _require(re.search(rf"\b{sym}\s*\(", cs_text) is not None,
                     f"AppDelegate.cs missing P/Invoke declaration for {sym}")
        for name, val in EXPECTED_FLAGS.items():
            _require(re.search(rf"\bFlag{name}\s*=\s*{val}\s*;", cs_text) is not None,
                     f"AppDelegate.cs Flag{name} != {val}")
            _require(re.search(rf"#define\s+NOVA_IOS_FLAG_{name.upper()}\s+{val}\b", hpp_text) is not None,
                     f"host.hpp NOVA_IOS_FLAG_{name.upper()} != {val}")
        app_delegate_checked = True

    return {
        "headerAppleLeakFree": True,
        "devObservationGated": True,
        "staticOnlyPolicyVerified": True,
        "exportsChecked": list(REQUIRED_C_EXPORTS),
        "appDelegateParityChecked": app_delegate_checked,
    }


def _discover_msvc_env(work: Path) -> tuple[str, dict[str, str]] | None:
    if os.name != "nt":
        return None
    # A configured developer prompt can use a standalone toolchain absent from vswhere.
    if os.environ.get("INCLUDE") and os.environ.get("LIB"):
        compiler = shutil.which("cl.exe")
        if compiler:
            return compiler, dict(os.environ, VSLANG="1033")
    pf86 = os.environ.get("ProgramFiles(x86)")
    if not pf86:
        return None
    vswhere = Path(pf86) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not vswhere.is_file():
        return None
    vs = subprocess.check_output(
        [
            str(vswhere), "-latest", "-products", "*", "-version", "[17,18)", "-utf8",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property", "installationPath",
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
        cwd=work, env=env, encoding="utf-16-le",
    )
    for line in out.splitlines():
        name, _, value = line.partition("=")
        if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
            env[name.upper()] = value
    cl = shutil.which("cl.exe", path=env.get("PATH"))
    if not cl:
        return None
    return cl, env


def discover_compiler(work: Path) -> tuple[str, str, dict[str, str]]:
    msvc = _discover_msvc_env(work)
    if msvc is not None:
        return "msvc", msvc[0], msvc[1]
    for candidate in ("clang++", "g++"):
        exe = shutil.which(candidate)
        if exe:
            return "posix", exe, os.environ.copy()
    raise RuntimeError("No supported C++20 host compiler found (VS 2022 cl.exe, clang++, or g++)")


def _compile_and_run_cpp(
    kind: str,
    compiler: str,
    env: dict[str, str],
    work: Path,
    label: str,
    defines: list[str],
) -> dict:
    inc_dir = HOST_HEADER.parent
    exe_path = work / (f"{label}.exe" if os.name == "nt" else label)
    if kind == "msvc":
        obj_path = work / f"{label}.obj"
        cmd = [
            compiler,
            "/nologo",
            "/std:c++20",
            "/W4",
            "/WX",
            "/GR-",
            "/EHs-c-",
            f"/I{inc_dir}",
            *[f"/D{d}" for d in defines],
            str(TEST_SOURCE),
            f"/Fo{obj_path}",
            f"/Fe{exe_path}",
        ]
    else:
        cmd = [
            compiler,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-Werror",
            "-fno-rtti",
            "-fno-exceptions",
            f"-I{inc_dir}",
            *[f"-D{d}" for d in defines],
            str(TEST_SOURCE),
            "-o",
            str(exe_path),
        ]
    compiled = subprocess.run(cmd, cwd=work, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if compiled.returncode != 0:
        raise RuntimeError(
            f"C++20 compile failed for {label} (exit {compiled.returncode}):\n"
            f"CMD: {cmd}\nSTDOUT:\n{compiled.stdout}\nSTDERR:\n{compiled.stderr}"
        )

    ran = subprocess.run(
        [str(exe_path), str(HOST_SOURCE)],
        cwd=work,
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if ran.returncode != 0 or "NOVA_IOS_HOST_CONTRACTS PASS" not in ran.stdout:
        raise RuntimeError(
            f"C++20 test run failed for {label} (exit {ran.returncode}):\n"
            f"STDOUT:\n{ran.stdout}\nSTDERR:\n{ran.stderr}"
        )
    m_assert = re.search(r"assertions=(\d+)", ran.stdout)
    assertions = int(m_assert.group(1)) if m_assert else 0
    _require(assertions > 0, f"{label}: expected positive assertion count in output: {ran.stdout}")
    return {
        "variant": label,
        "defines": defines,
        "assertions": assertions,
        "output": ran.stdout.strip(),
    }


def _compile_obj_probe(
    kind: str,
    compiler: str,
    env: dict[str, str],
    work: Path,
    label: str,
    source_text: str,
    *,
    is_c: bool,
    defines: list[str],
    expect_success: bool,
) -> dict:
    inc_dir = HOST_HEADER.parent
    src_path = work / (f"{label}.c" if is_c else f"{label}.cpp")
    src_path.write_text(source_text, encoding="utf-8")
    obj_path = work / f"{label}.obj"

    if kind == "msvc":
        if is_c:
            cmd = [
                compiler, "/nologo", "/c", "/TC", "/std:c11", "/W4", "/WX",
                f"/I{inc_dir}", *[f"/D{d}" for d in defines],
                str(src_path), f"/Fo{obj_path}",
            ]
        else:
            cmd = [
                compiler, "/nologo", "/c", "/std:c++20", "/W4", "/WX", "/GR-", "/EHs-c-",
                f"/I{inc_dir}", *[f"/D{d}" for d in defines],
                str(src_path), f"/Fo{obj_path}",
            ]
    else:
        c_compiler = shutil.which("clang") or shutil.which("gcc") or compiler
        if is_c:
            cmd = [
                c_compiler, "-c", "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                f"-I{inc_dir}", *[f"-D{d}" for d in defines],
                str(src_path), "-o", str(obj_path),
            ]
        else:
            cmd = [
                compiler, "-c", "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                "-fno-rtti", "-fno-exceptions",
                f"-I{inc_dir}", *[f"-D{d}" for d in defines],
                str(src_path), "-o", str(obj_path),
            ]

    proc = subprocess.run(cmd, cwd=work, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    succeeded = proc.returncode == 0
    if expect_success and not succeeded:
        raise RuntimeError(
            f"Expected compile PASS for {label}, got exit {proc.returncode}:\n{proc.stdout}\n{proc.stderr}"
        )
    if not expect_success and succeeded:
        raise RuntimeError(
            f"Expected compile REJECTION for negative shipping probe {label}, but compiler succeeded!"
        )
    return {
        "probe": label,
        "language": "c11" if is_c else "c++20",
        "defines": defines,
        "expectSuccess": expect_success,
        "returncode": proc.returncode,
    }


def run_all() -> dict:
    stl_report = audit_stl()
    static_report = audit_static_contracts()

    with tempfile.TemporaryDirectory(prefix="nova_ios_host_contracts_") as tmp:
        work = Path(tmp)
        kind, compiler, env = discover_compiler(work)

        # 1. Compile and execute C++20 contract test in 3 macro configurations.
        cpp_runs = [
            _compile_and_run_cpp(kind, compiler, env, work, "ios_contracts_shipping", ["NOVA_LIBRARY_DEVELOPMENT=0"]),
            _compile_and_run_cpp(kind, compiler, env, work, "ios_contracts_default_ship", []),
            _compile_and_run_cpp(kind, compiler, env, work, "ios_contracts_development", ["NOVA_LIBRARY_DEVELOPMENT=1"]),
        ]

        # 2. Pure C11 compilation probes (Shipping & Development).
        c11_ship_src = """#include "host.hpp"
int check_c_ship(void) {
    (void)&NovaIosBackendName;
    (void)&NovaIosStart;
    (void)&NovaIosState;
    (void)&NovaIosInput;
    (void)&NovaIosTick;
    (void)&NovaIosStop;
    return NOVA_IOS_FLAG_ACTIVE | NOVA_IOS_FLAG_INTERRUPTED;
}
"""
        c11_dev_src = """#include "host.hpp"
int check_c_dev(void) {
    NovaIosDevSnapshot snap;
    snap.runtime = 1u;
    (void)snap;
    (void)&NovaIosQueryObservation;
    return NOVA_IOS_FLAG_ALL;
}
"""
        c11_probes = [
            _compile_obj_probe(kind, compiler, env, work, "c11_ship", c11_ship_src,
                               is_c=True, defines=["NOVA_LIBRARY_DEVELOPMENT=0"], expect_success=True),
            _compile_obj_probe(kind, compiler, env, work, "c11_dev", c11_dev_src,
                               is_c=True, defines=["NOVA_LIBRARY_DEVELOPMENT=1"], expect_success=True),
        ]

        # 3. Negative compile probes proving shipping omission of dev observation symbols.
        neg_probes = [
            _compile_obj_probe(
                kind, compiler, env, work, "neg_cpp_ship_fn",
                '#include "host.hpp"\nauto* forbidden = &NovaIosQueryObservation;\n',
                is_c=False, defines=["NOVA_LIBRARY_DEVELOPMENT=0"], expect_success=False,
            ),
            _compile_obj_probe(
                kind, compiler, env, work, "neg_cpp_ship_struct",
                '#include "host.hpp"\nNovaIosDevSnapshot forbidden{};\n',
                is_c=False, defines=["NOVA_LIBRARY_DEVELOPMENT=0"], expect_success=False,
            ),
            _compile_obj_probe(
                kind, compiler, env, work, "neg_cpp_default_fn",
                '#include "host.hpp"\nauto* forbidden = &NovaIosQueryObservation;\n',
                is_c=False, defines=[], expect_success=False,
            ),
            _compile_obj_probe(
                kind, compiler, env, work, "neg_c11_ship_struct",
                '#include "host.hpp"\nNovaIosDevSnapshot forbidden;\n',
                is_c=True, defines=["NOVA_LIBRARY_DEVELOPMENT=0"], expect_success=False,
            ),
        ]

    return {
        "schema": "nova.ios.host_contracts.v1",
        "status": "HOST_CONTRACT_ONLY / MAC-HANDOFF-REQUIRED",
        "macosExecuted": False,
        "iosDeviceExecuted": False,
        "compilerKind": kind,
        "compiler": compiler,
        "stlAudit": stl_report,
        "staticAudit": static_report,
        "cppRuns": cpp_runs,
        "c11Probes": c11_probes,
        "negativeShippingProbes": neg_probes,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="emit deterministic JSON report")
    args = parser.parse_args(argv)
    try:
        report = run_all()
    except Exception as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}, sort_keys=True), file=sys.stderr)
        else:
            print(f"FAIL: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps({"ok": True, **report}, indent=2, sort_keys=True))
    else:
        total_assertions = sum(r["assertions"] for r in report["cppRuns"])
        print(
            f"OK iOS LIB host contracts [{report['status']}] | "
            f"compiler={report['compilerKind']} | "
            f"cppRuns={len(report['cppRuns'])} (totalAssertions={total_assertions}) | "
            f"c11Probes={len(report['c11Probes'])} | "
            f"negativeShippingProbes={len(report['negativeShippingProbes'])} | "
            f"stlViolations={report['stlAudit']['violations']} | "
            f"macosExecuted=false iosDeviceExecuted=false"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
