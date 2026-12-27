"""Host-side Metal LIB contract test runner & ADR-0012 zero-STL auditor.

HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED:
  Runs on Windows/Linux hosts only. Compiles and executes
  tests/library/platform/ios/metal_contract_test.cpp with strict zero-STL,
  no-exceptions, no-RTTI flags (/std:c++20 /W4 /WX /GR- /EHs-c- on MSVC),
  verifies ADR-0012 zero-STL compliance across the Metal LIB graphics files,
  audits CMakeLists.txt / graphics.cpp / pipeline.cpp Metal guard isolation,
  and syntax-checks graphics.cpp + pipeline.cpp under Windows D3D12 to prove
  zero regression on non-Apple builds.

  Does NOT compile metal.mm or quad_metal.metal with Apple Xcode 27 and does
  NOT claim macOS or physical iPhoneOS arm64 execution.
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]

CONTRACT_TEST = HERE / "metal_contract_test.cpp"
METAL_BACKEND = ROOT / "engine/rendering/library/src/metal.mm"
METAL_SHADER = ROOT / "engine/rendering/library/src/quad_metal.metal"
GRAPHICS_CPP = ROOT / "engine/rendering/library/src/graphics.cpp"
PIPELINE_CPP = ROOT / "engine/rendering/library/src/pipeline.cpp"
RENDERING_CMAKE = ROOT / "engine/rendering/library/CMakeLists.txt"
STL_SCANNER = ROOT / "scripts/library/check_lib_stl.py"

FORBIDDEN_STL_HEADERS = frozenset({
    "algorithm", "any", "array", "bitset", "chrono", "codecvt", "complex",
    "deque", "exception", "expected", "filesystem", "flat_map", "flat_set",
    "format", "forward_list", "fstream", "functional", "future", "iomanip",
    "ios", "iosfwd", "iostream", "istream", "iterator", "list", "locale",
    "map", "mdspan", "memory", "multimap", "multiset", "numeric", "optional",
    "ostream", "print", "queue", "random", "ranges", "regex", "set",
    "shared_mutex", "span", "sstream", "stack", "stdexcept", "streambuf",
    "string", "string_view", "strstream", "system_error", "thread", "tuple",
    "typeinfo", "unordered_map", "unordered_set", "valarray", "variant",
    "vector",
})

ALLOWED_STD_PRIMITIVES = frozenset({
    "nothrow", "nothrow_t", "move", "forward", "swap", "exchange", "declval",
    "initializer_list", "numeric_limits", "atomic", "atomic_flag",
    "memory_order", "memory_order_relaxed", "memory_order_consume",
    "memory_order_acquire", "memory_order_release", "memory_order_acq_rel",
    "memory_order_seq_cst", "mutex", "recursive_mutex", "unique_lock",
    "lock_guard", "condition_variable", "size_t", "ptrdiff_t", "nullptr_t",
    "max_align_t", "byte", "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "intptr_t", "uintptr_t",
    "integral_constant", "true_type", "false_type", "void_t",
})

ALLOWED_STD_PREFIXES = (
    "is_", "enable_if", "conditional", "remove_", "add_", "decay",
    "underlying_type", "make_signed", "make_unsigned",
)


def _strip_comments_and_strings(code: str) -> str:
    """Strip C/C++/ObjC++ comments and string/char literals preserving line count."""
    out: list[str] = []
    i = 0
    n = len(code)
    while i < n:
        ch = code[i]
        nxt = code[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and code[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (code[i] == "*" and code[i + 1] == "/"):
                if code[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch in ('"', "'"):
            quote = ch
            out.append(" ")
            i += 1
            while i < n and code[i] != quote:
                if code[i] == "\\" and i + 1 < n:
                    if code[i + 1] == "\n":
                        out.append("\n")
                    i += 2
                    continue
                if code[i] == "\n":
                    out.append("\n")
                i += 1
            i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def audit_zero_stl_text(label: str, text: str) -> list[str]:
    """Return ADR-0012 zero-STL violations found in C++/ObjC++ source text."""
    violations: list[str] = []
    for lineno, raw_line in enumerate(text.splitlines(), start=1):
        stripped = raw_line.strip()
        if stripped.startswith("//") or stripped.startswith("/*"):
            continue
        m = re.match(r'#\s*(?:include|import)\s*[<"]([^>"]+)[>"]', stripped)
        if m:
            hdr = m.group(1).strip()
            if hdr in FORBIDDEN_STL_HEADERS:
                violations.append(f"{label}:{lineno}: forbidden STL header <{hdr}>")

    joined = re.sub(r"\\\r?\n", "", text)
    cleaned = _strip_comments_and_strings(joined)
    for lineno, line in enumerate(cleaned.splitlines(), start=1):
        if re.search(r"\busing\s+namespace\s+std\b", line):
            violations.append(f"{label}:{lineno}: forbidden 'using namespace std'")
        if re.search(r"^\s*import\s+std(?:\.compat)?\s*;", line):
            violations.append(f"{label}:{lineno}: forbidden C++20 'import std'")
        for m in re.finditer(r"\bstd\s*::\s*([A-Za-z_][A-Za-z0-9_]*)", line):
            sym = m.group(1)
            if sym in ALLOWED_STD_PRIMITIVES or sym.startswith(ALLOWED_STD_PREFIXES):
                continue
            violations.append(f"{label}:{lineno}: forbidden STL symbol std::{sym}")
    return violations


def audit_zero_stl() -> dict:
    """Audit all Metal LIB graphics sources and run negative/positive detector self-tests."""
    targets = (METAL_BACKEND, GRAPHICS_CPP, PIPELINE_CPP, CONTRACT_TEST)
    violations: list[str] = []
    checked: list[str] = []
    for path in targets:
        if not path.is_file():
            raise FileNotFoundError(f"missing source file: {path}")
        rel = path.relative_to(ROOT).as_posix()
        checked.append(rel)
        violations.extend(audit_zero_stl_text(rel, path.read_text(encoding="utf-8")))

    negative_samples = (
        "#include <vector>\nint a = 0;\n",
        "#include <string>\nint a = 0;\n",
        "#include <memory>\nint a = 0;\n",
        "#include <filesystem>\nint a = 0;\n",
        "std::unordered_map<int, int> m;\n",
        "using namespace std;\n",
        "import std;\n",
    )
    for idx, sample in enumerate(negative_samples):
        if not audit_zero_stl_text(f"neg_{idx}", sample):
            raise RuntimeError(f"STL detector missed negative sample #{idx}: {sample!r}")

    if audit_zero_stl_text("pos_0", "#include <type_traits>\nstatic_assert(std::is_standard_layout_v<int>);\n"):
        raise RuntimeError("STL detector falsely flagged allowed ADR-0012 primitive std::is_standard_layout_v")

    if violations:
        raise RuntimeError("ADR-0012 zero-STL violations:\n  " + "\n  ".join(violations))

    repo_scanner_ran = False
    if STL_SCANNER.is_file():
        res = subprocess.run(
            [sys.executable, "-B", str(STL_SCANNER), "--target", "engine/rendering/library",
             "--target", "tests/library"],
            cwd=ROOT, capture_output=True, text=True, check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(f"check_lib_stl.py failed ({res.returncode}):\n{res.stdout}\n{res.stderr}")
        repo_scanner_ran = True

    return {
        "checkedFiles": checked,
        "violations": 0,
        "negativeSelfTestsPassed": len(negative_samples),
        "repoStlScannerPassed": repo_scanner_ran,
    }


def audit_metal_wiring() -> dict:
    """Verify strict APPLE && NOVA_GRAPHICS_METAL isolation across CMakeLists.txt, graphics.cpp, pipeline.cpp."""
    cmake_text = RENDERING_CMAKE.read_text(encoding="utf-8")
    graphics_text = GRAPHICS_CPP.read_text(encoding="utf-8")
    pipeline_text = PIPELINE_CPP.read_text(encoding="utf-8")

    required_cmake = (
        'option(NOVA_GRAPHICS_METAL',
        'elseif(APPLE AND NOVA_GRAPHICS_METAL)',
        'if(APPLE AND NOVA_GRAPHICS_METAL)',
        'enable_language(OBJCXX)',
        'set(_backend metal)',
        'set(_define NOVA_BACKEND_METAL)',
        'set(_backend_source src/metal.mm)',
        'set(_platform backends/metal/metal_device.mm)',
        'quad_metal.metal',
        '-std=ios-metal2.4',
        '-fobjc-arc',
        '"-framework Metal"',
        '"-framework QuartzCore"',
        '"-framework Foundation"',
        'NOVA_GRAPHICS_METAL=1',
    )
    for token in required_cmake:
        if token not in cmake_text:
            raise RuntimeError(f"CMakeLists.txt missing required Metal wiring token: {token}")

    # Ensure top-level project() remains LANGUAGES CXX only (zero impact on Windows/Web/Android).
    if "project(NovaGraphics VERSION 1.0.0 LANGUAGES CXX)" not in cmake_text:
        raise RuntimeError("CMakeLists.txt must keep top-level project() LANGUAGES CXX only")

    required_graphics = (
        "#elif defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL)",
        "current.target != resources::Target::Ios",
    )
    for token in required_graphics:
        if token not in graphics_text:
            raise RuntimeError(f"graphics.cpp missing required Metal dispatch token: {token}")

    required_pipeline = (
        "#elif defined(__APPLE__) && defined(NOVA_GRAPHICS_METAL)",
        "rhi::BackendType::Metal",
        'kVertexEntry = "vs"',
        'kFragmentEntry = "ps"',
        "rhi::PipelineMetalBinding",
        "rhi::MetalBindingRemap",
        "kVertexShaderDigest",
        "kFragmentShaderDigest",
        "rhi::PipelineOutputOrientation::Direct",
    )
    for token in required_pipeline:
        if token not in pipeline_text:
            raise RuntimeError(f"pipeline.cpp missing required Metal dispatch token: {token}")

    return {
        "cmakeTokensChecked": len(required_cmake),
        "graphicsTokensChecked": len(required_graphics),
        "pipelineTokensChecked": len(required_pipeline),
    }


def _discover_msvc_env(work: Path) -> tuple[str, dict[str, str]] | None:
    if os.name != "nt":
        return None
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


def _discover_compiler(work: Path) -> tuple[str, str, dict[str, str]]:
    msvc = _discover_msvc_env(work)
    if msvc is not None:
        return "msvc", msvc[0], msvc[1]
    for candidate in ("clang++", "g++"):
        exe = shutil.which(candidate)
        if exe:
            return "posix", exe, os.environ.copy()
    raise RuntimeError("No supported C++20 host compiler found (VS 2022 cl.exe, clang++, or g++)")


def _include_dirs() -> list[Path]:
    return [
        ROOT / "engine/rendering/library/src",
        ROOT / "engine/rendering/library/public",
        ROOT / "engine/rendering/rhi",
        ROOT / "engine/foundation",
        ROOT / "engine/asset/library/src",
        ROOT / "engine/asset/library/public",
        ROOT / "engine/scene/library/public",
        ROOT / "engine/library/public",
    ]


def run_host_compile_and_tests() -> dict:
    """Compile and run metal_contract_test.cpp and syntax-check Windows D3D12 graphics/pipeline."""
    with tempfile.TemporaryDirectory(prefix="nova_metal_contracts_") as tmp:
        work = Path(tmp)
        kind, compiler, env = _discover_compiler(work)
        exe = work / ("metal_contract_test.exe" if kind == "msvc" else "metal_contract_test")
        includes = _include_dirs()

        if kind == "msvc":
            compile_cmd = [
                compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/GR-", "/EHs-c-",
                "/permissive-", "/utf-8", "/Zc:__cplusplus", "/D_HAS_EXCEPTIONS=0",
                *(f"/I{inc}" for inc in includes),
                f"/Fo{work}\\",
                f"/Fe{exe}",
                str(CONTRACT_TEST),
            ]
        else:
            compile_cmd = [
                compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                *(f"-I{inc}" for inc in includes),
                str(CONTRACT_TEST),
                "-o", str(exe),
            ]

        comp = subprocess.run(compile_cmd, cwd=work, env=env, capture_output=True, text=True, check=False)
        if comp.returncode != 0:
            raise RuntimeError(
                f"metal_contract_test.cpp compile failed ({comp.returncode}):\n{comp.stdout}\n{comp.stderr}"
            )

        # 1. Default __FILE__-derived invocation.
        run_default = subprocess.run([str(exe)], cwd=work, env=env, capture_output=True, text=True, check=False)
        if run_default.returncode != 0 or "NOVA_IOS_METAL_LIB_CONTRACT PASS" not in run_default.stdout:
            raise RuntimeError(
                f"metal_contract_test default run failed ({run_default.returncode}):\n"
                f"{run_default.stdout}\n{run_default.stderr}"
            )
        if "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED" not in run_default.stdout:
            raise RuntimeError("metal_contract_test output missing HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED banner")

        # 2. Explicit argv paths invocation.
        run_explicit = subprocess.run(
            [str(exe), str(METAL_SHADER), str(METAL_BACKEND)],
            cwd=work, env=env, capture_output=True, text=True, check=False,
        )
        if run_explicit.returncode != 0 or "NOVA_IOS_METAL_LIB_CONTRACT PASS" not in run_explicit.stdout:
            raise RuntimeError(
                f"metal_contract_test explicit run failed ({run_explicit.returncode}):\n"
                f"{run_explicit.stdout}\n{run_explicit.stderr}"
            )

        # 3. Negative missing-shader test must fail with non-zero exit code.
        run_neg = subprocess.run(
            [str(exe), str(work / "missing.metal"), str(METAL_BACKEND)],
            cwd=work, env=env, capture_output=True, text=True, check=False,
        )
        if run_neg.returncode == 0:
            raise RuntimeError("metal_contract_test unexpectedly succeeded on missing shader file")

        # 4. Syntax-check graphics.cpp and pipeline.cpp on Windows D3D12 (proving zero impact on non-Apple builds).
        stub_gen = work / "stub_generated"
        stub_gen.mkdir(parents=True, exist_ok=True)
        (stub_gen / "quad_shaders.hpp").write_text(
            "#pragma once\n"
            "namespace nova::graphics::detail {\n"
            "inline constexpr unsigned char kVertexShader[] = { 0x44, 0x58, 0x42, 0x43 };\n"
            "inline constexpr unsigned char kFragmentShader[] = { 0x44, 0x58, 0x42, 0x43 };\n"
            "} // namespace nova::graphics::detail\n",
            encoding="ascii",
        )
        syntax_checked: list[str] = []
        for src in (GRAPHICS_CPP, PIPELINE_CPP):
            if kind == "msvc":
                syn_cmd = [
                    compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/GR-", "/EHs-c-",
                    "/permissive-", "/utf-8", "/Zc:__cplusplus", "/D_HAS_EXCEPTIONS=0",
                    "/DNOVA_BACKEND_D3D12=1", "/DNOVA_SHIPPING=1", "/Zs",
                    f"/I{stub_gen}",
                    *(f"/I{inc}" for inc in includes),
                    str(src),
                ]
            else:
                syn_cmd = [
                    compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                    "-DNOVA_BACKEND_D3D12=1", "-DNOVA_SHIPPING=1", "-fsyntax-only",
                    f"-I{stub_gen}",
                    *(f"-I{inc}" for inc in includes),
                    str(src),
                ]
            syn = subprocess.run(syn_cmd, cwd=work, env=env, capture_output=True, text=True, check=False)
            if syn.returncode != 0:
                raise RuntimeError(
                    f"Non-Apple D3D12 syntax check failed for {src.name} ({syn.returncode}):\n"
                    f"{syn.stdout}\n{syn.stderr}"
                )
            syntax_checked.append(src.relative_to(ROOT).as_posix())

        # 5. Syntax-check pipeline.cpp Metal branch (__APPLE__=1, NOVA_GRAPHICS_METAL=1) with stub metallib header.
        metal_stub = work / "stub_metal_generated"
        metal_stub.mkdir(parents=True, exist_ok=True)
        (metal_stub / "quad_shaders.hpp").write_text(
            "#pragma once\n"
            "namespace nova::graphics::detail {\n"
            "inline constexpr unsigned char kVertexShader[] = { 0x4d, 0x54, 0x4c, 0x42 };\n"
            "inline constexpr unsigned char kFragmentShader[] = { 0x4d, 0x54, 0x4c, 0x42 };\n"
            "inline constexpr unsigned char kVertexShaderDigest[32] = {};\n"
            "inline constexpr unsigned char kFragmentShaderDigest[32] = {};\n"
            "} // namespace nova::graphics::detail\n",
            encoding="ascii",
        )
        if kind == "msvc":
            metal_syn_cmd = [
                compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/GR-", "/EHs-c-",
                "/permissive-", "/utf-8", "/Zc:__cplusplus", "/D_HAS_EXCEPTIONS=0",
                "/D__APPLE__=1", "/DNOVA_GRAPHICS_METAL=1", "/DNOVA_SHIPPING=1", "/Zs",
                f"/I{metal_stub}",
                *(f"/I{inc}" for inc in includes),
                str(PIPELINE_CPP),
            ]
        else:
            metal_syn_cmd = [
                compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                "-D__APPLE__=1", "-DNOVA_GRAPHICS_METAL=1", "-DNOVA_SHIPPING=1", "-fsyntax-only",
                f"-I{metal_stub}",
                *(f"-I{inc}" for inc in includes),
                str(PIPELINE_CPP),
            ]
        metal_syn = subprocess.run(metal_syn_cmd, cwd=work, env=env, capture_output=True, text=True, check=False)
        if metal_syn.returncode != 0:
            raise RuntimeError(
                f"Metal branch syntax check failed for pipeline.cpp ({metal_syn.returncode}):\n"
                f"{metal_syn.stdout}\n{metal_syn.stderr}"
            )

        return {
            "compilerKind": kind,
            "compiler": compiler,
            "defaultRunOutput": run_default.stdout.strip(),
            "explicitRunRc": run_explicit.returncode,
            "negativeMissingShaderRc": run_neg.returncode,
            "d3d12RegressionSyntaxChecked": syntax_checked,
            "metalPipelineSyntaxChecked": PIPELINE_CPP.relative_to(ROOT).as_posix(),
        }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit JSON summary to stdout")
    args = parser.parse_args(argv)

    summary = {
        "status": "PASS",
        "scope": "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED",
        "macOsExecuted": False,
        "iosDeviceExecuted": False,
        "stlAudit": audit_zero_stl(),
        "wiringAudit": audit_metal_wiring(),
        "hostCompileAndRun": run_host_compile_and_tests(),
    }

    if args.json:
        print(json.dumps(summary, indent=2, sort_keys=True))
    else:
        print(
            "NOVA_IOS_METAL_CONTRACTS_RUNNER PASS "
            f"[HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED | compiler={summary['hostCompileAndRun']['compilerKind']} "
            f"| stl_violations=0 | d3d12_syntax_ok={len(summary['hostCompileAndRun']['d3d12RegressionSyntaxChecked'])} "
            "| macOS/Xcode27+iPhoneOS_arm64_NOT_EXECUTED]"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
