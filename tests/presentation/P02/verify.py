#!/usr/bin/env python3
"""P02 Unified Shader Container Reader & Pipeline Contract Verification Suite.

Run from NovaEngine root (PowerShell 5.1):
    python -B tests/presentation/P02/verify.py --output "$env:TEMP\\nova-swarm-p02"
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SHADER_DIR = ROOT / "engine" / "rendering" / "shader"
RENDERER_INC = ROOT / "engine" / "runtime_2d" / "renderer_shader_v2.inc"

OWN_FLAGS = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
NODE_FLAGS = (
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sSTACK_SIZE=1048576",
    "-sABORTING_MALLOC=0",
)

FORBIDDEN_STL_SRC = re.compile(
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|numeric_limits|is_\w+)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)


def check_stl_purity() -> None:
    files = sorted([*SHADER_DIR.glob("*.hpp"), *SHADER_DIR.glob("*.cpp"), *SHADER_DIR.glob("*.inc"),
                    RENDERER_INC, *HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    for path in files:
        text = path.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        if hit is not None:
            raise RuntimeError(f"ADR-0012 STL violation in {path.relative_to(ROOT).as_posix()}: {hit.group(0)}")
    print(f"P02-PURITY PASS files={len(files)} stl_violations=0", flush=True)


def setup_emscripten_env(out_dir: Path) -> dict[str, str]:
    sys.path.insert(0, str(ROOT / "tests" / "shader_runtime"))
    import verify as sr_verify  # type: ignore

    out_dir.mkdir(parents=True, exist_ok=True)
    if not os.environ.get("NOVA_TOOLCHAIN_ROOT") and Path(r"C:\nv41sdk\emsdk\install\emscripten").is_dir():
        os.environ["NOVA_TOOLCHAIN_ROOT"] = r"C:\nv41sdk"
    env = sr_verify.build_env(out_dir)
    if shutil.which("em++", path=env.get("PATH")) is None:
        raise RuntimeError("em++ not found in PATH, NOVA_TOOLCHAIN_ROOT, or .NET Emscripten pack")
    if shutil.which("node", path=env.get("PATH")) is None:
        raise RuntimeError("node not found in PATH")
    return env


def run_cmd(cmd: list[str], *, env: dict[str, str], cwd: Path, label: str) -> str:
    exe = cmd[0]
    resolved = shutil.which(exe, path=env.get("PATH")) or exe
    full = [resolved, *cmd[1:]]
    if os.name == "nt" and resolved.lower().endswith((".bat", ".cmd")):
        full = ["cmd", "/c", *full]
    res = subprocess.run(full, cwd=str(cwd), env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if res.returncode != 0:
        raise RuntimeError(f"[{label}] exit={res.returncode}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res.stdout


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", default=str(Path(tempfile.gettempdir()) / "nova-swarm-p02"))
    args = parser.parse_args()
    out_dir = Path(args.output).resolve()
    if out_dir.is_relative_to(ROOT):
        raise RuntimeError(f"output dir must be strictly outside repository: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    check_stl_purity()
    env = setup_emscripten_env(out_dir)

    inc_flags = [
        f"-I{ROOT / 'engine' / 'foundation'}",
        f"-I{ROOT / 'engine' / 'rendering'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'rhi'}",
    ]

    # 1. Standalone header self-containment checks (CPP_STYLE.md §2.2).
    for hdr in ("shader/shader_package.hpp", "shader/shader_pipeline_contract.hpp", "shader/shader.hpp"):
        probe = out_dir / f"hdr_{hdr.replace('/', '_').replace('.', '_')}.cpp"
        probe.write_text(f'#include "{hdr}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        run_cmd(["em++", *OWN_FLAGS, "-fsyntax-only", *inc_flags, str(probe)],
                env=env, cwd=out_dir, label=f"header-{hdr}")
    print("P02-HEADERS PASS standalone_headers=3", flush=True)

    # 2. Build & run P02 C++20 container & mismatch-vector suite via CMake + Ninja + Emscripten.
    build_dir = out_dir / "build"
    if not (build_dir / "build.ninja").is_file():
        run_cmd([
            "emcmake", "cmake", "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
        ], env=env, cwd=out_dir, label="cmake-configure")
    run_cmd(["cmake", "--build", str(build_dir), "--parallel", "4"], env=env, cwd=out_dir, label="cmake-build")

    js_bin = build_dir / "nova_p02_shader_container_tests.js"
    stdout = run_cmd(["node", str(js_bin)], env=env, cwd=out_dir, label="run-p02-tests")
    print(stdout.strip(), flush=True)
    if "failures=0" not in stdout:
        raise RuntimeError(f"P02 test suite reported failures:\n{stdout}")

    # 3. Compile-check engine/runtime_2d/renderer_shader_v2.inc directly inside a minimal
    #    matching Renderer2D harness (independent of concurrent edits to renderer_2d.cpp)
    #    across both WebGL2 and Vulkan graphics profiles to prove zero warnings/errors!
    inc_probe = out_dir / "renderer_shader_v2_probe.cpp"
    inc_probe.write_text(
        '''#include <stdint.h>
#include <string.h>
#include "batch_frames2d.hpp"
#include "core/pipeline_cache.hpp"
#include "core/render_pipeline.hpp"
#include "shader/shader_runtime.hpp"

namespace nova::runtime2d {
namespace {
#define R2D_NOINLINE
inline constexpr uint32_t kBuiltinCount = 10u;
struct BlendSpec {
    bool enabled;
    rhi::BlendFactor srcColor;
    rhi::BlendFactor dstColor;
    rhi::BlendFactor srcAlpha;
    rhi::BlendFactor dstAlpha;
};
inline constexpr BlendSpec kBlends[5] = {
    {false, rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendFactor::Zero},
    {true, rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha},
    {true, rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendFactor::One},
    {true, rhi::BlendFactor::DstColor, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha},
    {true, rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha},
};
[[nodiscard]] const char* BuiltinName(uint32_t) noexcept { return "Runtime2D.QuadOpaque"; }
[[nodiscard]] Error MakeRendererError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Probe"), StringView(msg), pos};
}
struct Renderer2DConfig {
    rhi::IDevice* device = nullptr;
    Span<const uint8_t> shaderManifestV2{};
    Span<const uint8_t> builtinNvsh{};
    StringView buildId{};
};
struct WarmupState {
    shader::ShaderPackageManifest package{};
    Array<uint8_t> cachedWarmupBundleBytes{};
    shader::ShaderLibrary* shaderLibrary = nullptr;
    shader::PackageLeaseToken lease{};
};
struct WarmupStats {
    bool diskCacheCompatible = false;
    bool diskCacheResetRequired = false;
};
struct Renderer2DImpl {
    struct BuiltinTargets {
        rhi::Format format = rhi::Format::RGBA8Unorm;
        rhi::PipelineLayoutHandle quadLayout{};
        rhi::PipelineLayoutHandle meshLayout{};
        rhi::RenderPipelineHandle* outputs[kBuiltinCount]{};
    };
    AllocatorContext allocator{};
    String buildId{};
    WarmupState* projectWarmup = nullptr;
    WarmupStats warmupStats{};
    Result<void> (*warmupBuiltins)(Renderer2DImpl&, rhi::IDevice&, const BuiltinTargets&) noexcept = nullptr;
    Result<void> (*rebindProjectWarmup)(Renderer2DImpl&, rhi::IDevice&) noexcept = nullptr;
};
Result<void> EnsureProjectWarmupStateInternal(Renderer2DImpl&) noexcept { return Result<void>::Success(); }
Result<void> RebuildPipelineIndexInternal(Renderer2DImpl&, uint32_t) noexcept { return Result<void>::Success(); }
Result<void> InitializeShaderLibraryInternal(Renderer2DImpl&, rhi::IDevice&) noexcept { return Result<void>::Success(); }

#include "renderer_shader_v2.inc"

} // namespace
} // namespace nova::runtime2d

int main() {
    auto fn = &nova::runtime2d::PrepareBuiltins;
    return fn != nullptr ? 0 : 1;
}
''',
        encoding="utf-8",
    )
    inc_probe_flags = [
        *inc_flags,
        f"-I{ROOT / 'engine' / 'runtime_2d'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'core'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'renderer_2d'}",
        f"-I{ROOT / 'engine' / 'camera' / '2d'}",
        f"-I{ROOT / 'engine' / 'diagnostics'}",
        f"-I{ROOT / 'engine' / 'scene'}",
        f"-I{ROOT / 'engine' / 'platform' / 'core'}",
        f"-I{ROOT / 'engine' / 'asset'}",
        f"-I{ROOT / 'engine' / 'kernel'}",
    ]
    for profile_macro in ("NOVA_BACKEND_WEBGL2", "NOVA_BACKEND_VULKAN"):
        run_cmd([
            "em++", *OWN_FLAGS, f"-D{profile_macro}=1", "-fsyntax-only", *inc_probe_flags, str(inc_probe),
        ], env=env, cwd=out_dir, label=f"compile-renderer-inc-{profile_macro}")
    print("P02-RENDERER2D-INC PASS renderer_shader_v2.inc compiled cleanly for WebGL2 and Vulkan", flush=True)

    print("P02 ALL PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
