"""Host-side Metal LIB contract test runner & ADR-0012 zero-STL auditor.

HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED:
  Runs on Windows/Linux hosts only. Compiles and executes
  tests/library/platform/ios/metal_contract_test.cpp with strict zero-STL,
  no-exceptions, no-RTTI flags (/std:c++20 /W4 /WX /GR- /EHs-c- on MSVC),
  verifies ADR-0012 zero-STL compliance across the Metal LIB graphics files,
  audits CMakeLists.txt / graphics.cpp / pipeline.cpp Metal guard isolation,
  checks D3D12 syntax and exercises real RHI capture commands on a recorder.
  --objcxx-compiler PATH optionally syntax-checks the original metal.mm with
  host clang++ and minimal declaration stubs, without linking Apple APIs.

  Does NOT compile metal.mm or quad_metal.metal with Apple Xcode 27 and does
  NOT claim macOS or physical iPhoneOS arm64 execution.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
if __package__:
    from .run_ios_host_contracts import discover_compiler
else:
    sys.path.insert(0, str(HERE))
    from run_ios_host_contracts import discover_compiler

ROOT = HERE.parents[3]

CONTRACT_TEST = HERE / "metal_contract_test.cpp"
METAL_BACKEND = ROOT / "engine/rendering/library/src/metal.mm"
METAL_SHADER = ROOT / "engine/rendering/library/src/quad_metal.metal"
GRAPHICS_CPP = ROOT / "engine/rendering/library/src/graphics.cpp"
PIPELINE_CPP = ROOT / "engine/rendering/library/src/pipeline.cpp"
RENDER_CPP = ROOT / "engine/rendering/library/src/render.cpp"
RHI = ROOT / "engine/rendering/rhi"
RHI_UNITS = (
    "device/rhi_types.cpp", "device/device_base.cpp", "device/release_owner.cpp",
    "resources/format.cpp", "resources/descriptors.cpp", "resources/upload_ring.cpp",
    "resources/deferred_deletion.cpp", "binding/binding.cpp", "binding/pipeline.cpp",
    "binding/pipeline_cache.cpp", "commands/command_stream.cpp", "commands/command_encoder.cpp",
    "sync/barrier_compiler.cpp", "sync/tracker.cpp",
)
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


def _capture(command, *, cwd, env=None):
    # Isolated Python ignores PYTHONUTF8. On Windows compiler output may
    # combine UTF-8 paths with localised diagnostics. Preserve undecodable
    # bytes instead of losing an entire pipe to a reader-thread exception.
    return subprocess.run(command, cwd=cwd, env=env, capture_output=True,
                          encoding="utf-8", errors="backslashreplace", check=False)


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
    targets = (METAL_BACKEND, GRAPHICS_CPP, PIPELINE_CPP, RENDER_CPP, RENDER_CPP.with_name("graphics_internal.hpp"),
               CONTRACT_TEST)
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
        res = _capture(
            [sys.executable, "-B", str(STL_SCANNER), "--target", "engine/rendering/library",
             "--target", "tests/library"],
            cwd=ROOT,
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


def _objcxx_syntax(clang: Path, work: Path, env: dict[str, str], msvc: bool) -> dict:
    """Only check ObjC++ language and engine declarations, never SDK compatibility."""
    headers = {
        "Foundation/Foundation.h": """
typedef double CGFloat;
struct CGSize { CGFloat width, height; };
inline CGSize CGSizeMake(CGFloat width, CGFloat height) { return {width, height}; }
#define YES 1
__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (bool)isKindOfClass:(Class)cls;
@end
@interface NSThread : NSObject
+ (bool)isMainThread;
@end
""",
        "Metal/Metal.h": "enum MTLPixelFormat { MTLPixelFormatBGRA8Unorm = 80 };\n",
        "QuartzCore/CAMetalLayer.h": """
@interface CAMetalLayer : NSObject
@property MTLPixelFormat pixelFormat;
@property bool framebufferOnly;
@property CGSize drawableSize;
@end
""",
        "TargetConditionals.h": "#define TARGET_OS_IOS 1\n",
    }
    stubs = work / "objcxx_declarations"
    for name, declarations in headers.items():
        path = stubs / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("#pragma once\n" + declarations, encoding="ascii")
    cmd = [
        str(clang.resolve(strict=True)), "-std=c++20", "-Werror", "-Wall", "-Wextra", "-fsyntax-only",
        "-fno-exceptions", "-fno-rtti", "-fobjc-runtime=ios-15.0", "-fobjc-arc", "-fblocks",
        "-DNOVA_GRAPHICS_METAL=1", "-DNOVA_SHIPPING=1", f"-I{stubs}", *(f"-I{inc}" for inc in _include_dirs()),
    ]
    if msvc:
        cmd.extend(["--target=x86_64-pc-windows-msvc", "-fms-compatibility-version=19.44",
                    "-D_CRT_USE_BUILTIN_OFFSETOF", "-D_HAS_EXCEPTIONS=0"])
        for path in env.get("INCLUDE", "").split(";"):
            if path:
                cmd.extend(["-isystem", path])
    for simulator in (1, 0):
        checked = _capture(
            [*cmd, f"-DTARGET_OS_SIMULATOR={simulator}", str(METAL_BACKEND)], cwd=work, env=env,
        )
        rejected = checked.returncode != 0 and "NovaGraphics Metal backend requires iPhoneOS" in checked.stderr
        if (simulator and not rejected) or (not simulator and checked.returncode):
            raise RuntimeError(f"ObjC++ stub check failed (TARGET_OS_SIMULATOR={simulator}):\n{checked.stderr}")
    return {"compiler": cmd[0], "scope": "HOST DECLARATIONS ONLY", "appleSdk": False,
            "simulatorGuardRejected": True, "syntaxChecked": METAL_BACKEND.relative_to(ROOT).as_posix()}


def run_host_compile_and_tests(objcxx_compiler: Path | None = None) -> dict:
    """Compile host checks, optionally including unmodified metal.mm against stubs."""
    with tempfile.TemporaryDirectory(prefix="nova_metal_contracts_") as tmp:
        work = Path(tmp)
        kind, compiler, env = discover_compiler(work)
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

        comp = _capture(compile_cmd, cwd=work, env=env)
        if comp.returncode != 0:
            raise RuntimeError(
                f"metal_contract_test.cpp compile failed ({comp.returncode}):\n{comp.stdout}\n{comp.stderr}"
            )

        # 1. Default __FILE__-derived invocation.
        run_default = _capture([str(exe)], cwd=work, env=env)
        if run_default.returncode != 0 or "NOVA_IOS_METAL_LIB_CONTRACT PASS" not in run_default.stdout:
            raise RuntimeError(
                f"metal_contract_test default run failed ({run_default.returncode}):\n"
                f"{run_default.stdout}\n{run_default.stderr}"
            )
        if "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED" not in run_default.stdout:
            raise RuntimeError("metal_contract_test output missing HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED banner")

        # 2. Explicit argv paths invocation.
        run_explicit = _capture(
            [str(exe), str(METAL_SHADER), str(METAL_BACKEND)],
            cwd=work, env=env,
        )
        if run_explicit.returncode != 0 or "NOVA_IOS_METAL_LIB_CONTRACT PASS" not in run_explicit.stdout:
            raise RuntimeError(
                f"metal_contract_test explicit run failed ({run_explicit.returncode}):\n"
                f"{run_explicit.stdout}\n{run_explicit.stderr}"
            )

        # 3. Negative missing-shader test must fail with non-zero exit code.
        run_neg = _capture(
            [str(exe), str(work / "missing.metal"), str(METAL_BACKEND)],
            cwd=work, env=env,
        )
        if run_neg.returncode != 10 or "Unable to read quad_metal.metal" not in run_neg.stderr:
            raise RuntimeError(f"unexpected missing shader result ({run_neg.returncode}): {run_neg.stderr}")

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
        for src in (GRAPHICS_CPP, PIPELINE_CPP, RENDER_CPP):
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
            syn = _capture(syn_cmd, cwd=work, env=env)
            if syn.returncode != 0:
                raise RuntimeError(
                    f"Non-Apple D3D12 syntax check failed for {src.name} ({syn.returncode}):\n"
                    f"{syn.stdout}\n{syn.stderr}"
                )
            syntax_checked.append(src.relative_to(ROOT).as_posix())

        # 5. Link the production Metal render logic to a host RHI command recorder.
        # Only the pipeline translation unit needs __APPLE__ and the stub metallib.
        # Use a distinct object name for the two pipeline.cpp files on MSVC.
        metal_stub = work / "stub_metal_generated"
        metal_stub.mkdir(parents=True, exist_ok=True)
        (metal_stub / "quad_shaders.hpp").write_text(
            "#pragma once\n"
            "namespace nova::graphics::detail {\n"
            "inline constexpr unsigned char kVertexShader[] = { 0x4d, 0x54, 0x4c, 0x42 };\n"
            "inline constexpr unsigned char kFragmentShader[] = { 0x4d, 0x54, 0x4c, 0x42 };\n"
            "inline constexpr unsigned char kVertexShaderDigest[32] = {1};\n"
            "inline constexpr unsigned char kFragmentShaderDigest[32] = {1};\n"
            "} // namespace nova::graphics::detail\n",
            encoding="ascii",
        )
        pipeline = work / ("graphics_pipeline.obj" if kind == "msvc" else "graphics_pipeline.o")
        if kind == "msvc":
            metal_syn_cmd = [
                compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/GR-", "/EHs-c-",
                "/permissive-", "/utf-8", "/Zc:__cplusplus", "/D_HAS_EXCEPTIONS=0",
                "/D__APPLE__=1", "/DNOVA_GRAPHICS_METAL=1", "/DNOVA_SHIPPING=1", "/c", f"/Fo{pipeline}",
                f"/I{metal_stub}",
                *(f"/I{inc}" for inc in includes),
                str(PIPELINE_CPP),
            ]
        else:
            metal_syn_cmd = [
                compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                "-D__APPLE__=1", "-DNOVA_GRAPHICS_METAL=1", "-DNOVA_SHIPPING=1", "-c", "-o", str(pipeline),
                f"-I{metal_stub}",
                *(f"-I{inc}" for inc in includes),
                str(PIPELINE_CPP),
            ]
        metal_syn = _capture(metal_syn_cmd, cwd=work, env=env)
        if metal_syn.returncode != 0:
            raise RuntimeError(
                f"Metal branch syntax check failed for pipeline.cpp ({metal_syn.returncode}):\n"
                f"{metal_syn.stdout}\n{metal_syn.stderr}"
            )

        define = "/D" if kind == "msvc" else "-D"
        capture_cmd = [
            *compile_cmd, f"{define}NOVA_GRAPHICS_METAL=1", f"{define}NOVA_SHIPPING=1",
            str(pipeline), str(RENDER_CPP), str(ROOT / "engine/foundation/nova_foundation.cpp"),
            *(str(RHI / src) for src in RHI_UNITS),
        ]
        build = _capture(capture_cmd, cwd=work, env=env)
        if build.returncode:
            raise RuntimeError(f"Metal command recorder build failed:\n{build.stdout}\n{build.stderr}")
        recorded = _capture([str(exe)], cwd=work, env=env)
        if recorded.returncode or "NOVA_IOS_CAPTURE_COMMANDS PASS" not in recorded.stdout:
            raise RuntimeError(f"Metal capture command test failed:\n{recorded.stdout}\n{recorded.stderr}")

        return {
            "compilerKind": kind,
            "compiler": compiler,
            "defaultRunOutput": run_default.stdout.strip(),
            "explicitRunRc": run_explicit.returncode,
            "negativeMissingShaderRc": run_neg.returncode,
            "d3d12RegressionSyntaxChecked": syntax_checked,
            "metalPipelineSyntaxChecked": PIPELINE_CPP.relative_to(ROOT).as_posix(),
            "metalCaptureHostOutput": recorded.stdout.strip(),
            "objcxxHostSyntax": (_objcxx_syntax(objcxx_compiler, work, env, kind == "msvc")
                                 if objcxx_compiler else None),
        }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit JSON summary to stdout")
    parser.add_argument("--objcxx-compiler", type=Path, help="Host clang++ executable for optional ObjC++ stub checks")
    args = parser.parse_args(argv)

    summary = {
        "status": "PASS",
        "scope": "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED",
        "macOsExecuted": False,
        "iosDeviceExecuted": False,
        "stlAudit": audit_zero_stl(),
        "wiringAudit": audit_metal_wiring(),
        "hostCompileAndRun": run_host_compile_and_tests(args.objcxx_compiler),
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
