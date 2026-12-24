#!/usr/bin/env python3
"""P02 Unified Shader Container Reader & Pipeline Contract Verification Suite.

Run from NovaEngine root (PowerShell 5.1):
    python -B tests/presentation/P02/verify.py --output "$env:TEMP\\nova-swarm-p02"
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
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


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path = ROOT) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
    return resolved


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


def _validate_timeout(timeout: int | float) -> int | float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _validate_cmd(cmd: list[str]) -> list[str]:
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess argument: {item!r}")
    return cmd


def check_stl_purity() -> list[str]:
    files = sorted([*SHADER_DIR.glob("*.hpp"), *SHADER_DIR.glob("*.cpp"), *SHADER_DIR.glob("*.inc"),
                    RENDERER_INC, *HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    checked: list[str] = []
    for path in files:
        rel = path.relative_to(ROOT).as_posix()
        checked.append(rel)
        text = path.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        if hit is not None:
            raise RuntimeError(f"ADR-0012 STL violation in {rel}: {hit.group(0)}")
    print(f"P02-PURITY PASS files={len(files)} stl_violations=0", flush=True)
    return checked


def setup_emscripten_env(out_dir: Path) -> dict[str, str]:
    sys.path.insert(0, str(ROOT / "tests" / "shader_runtime"))
    import verify as sr_verify  # type: ignore

    out_dir.mkdir(parents=True, exist_ok=True)
    if not os.environ.get("NOVA_TOOLCHAIN_ROOT") and Path(r"C:\nv41sdk\emsdk\install\emscripten").is_dir():
        os.environ["NOVA_TOOLCHAIN_ROOT"] = r"C:\nv41sdk"
    env = dict(sr_verify.build_env(out_dir))
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if shutil.which("em++", path=env.get("PATH")) is None:
        raise RuntimeError("em++ not found in PATH, NOVA_TOOLCHAIN_ROOT, or .NET Emscripten pack")
    if shutil.which("node", path=env.get("PATH")) is None:
        raise RuntimeError("node not found in PATH")
    return env


def run_cmd(cmd: list[str], *, env: dict[str, str], cwd: Path, label: str, timeout: int | float = 300) -> str:
    valid_timeout = _validate_timeout(timeout)
    exe = cmd[0]
    resolved = shutil.which(exe, path=env.get("PATH")) or exe
    full = [resolved, *cmd[1:]]
    if os.name == "nt" and resolved.lower().endswith((".bat", ".cmd")):
        full = ["cmd", "/c", *full]
    _validate_cmd(full)
    run_env = dict(env)
    run_env["PYTHONDONTWRITEBYTECODE"] = "1"
    res = subprocess.run(
        full,
        cwd=str(cwd),
        env=run_env,
        shell=False,
        timeout=valid_timeout,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if res.returncode != 0:
        raise RuntimeError(f"[{label}] exit={res.returncode}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res.stdout


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", default=str(Path(tempfile.gettempdir()) / "nova-swarm-p02"))
    args = parser.parse_args()
    try:
        out_dir = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)

    checked_files = check_stl_purity()
    env = setup_emscripten_env(out_dir)

    inc_flags = [
        f"-I{ROOT / 'engine' / 'foundation'}",
        f"-I{ROOT / 'engine' / 'rendering'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'rhi'}",
    ]

    # 1. Standalone header self-containment checks (CPP_STYLE.md §2.2).
    standalone_headers = ("shader/shader_package.hpp", "shader/shader_pipeline_contract.hpp", "shader/shader.hpp")
    for hdr in standalone_headers:
        probe = out_dir / f"hdr_{hdr.replace('/', '_').replace('.', '_')}.cpp"
        probe.write_text(f'#include "{hdr}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        run_cmd(["em++", *OWN_FLAGS, "-fsyntax-only", *inc_flags, str(probe)],
                env=env, cwd=out_dir, label=f"header-{hdr}", timeout=180)
    print("P02-HEADERS PASS standalone_headers=3", flush=True)

    # 2. Build & run P02 C++20 container & mismatch-vector suite via CMake + Ninja + Emscripten.
    build_dir = out_dir / "build"
    if not (build_dir / "build.ninja").is_file():
        run_cmd([
            "emcmake", "cmake", "-S", str(HERE), "-B", str(build_dir), "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
        ], env=env, cwd=out_dir, label="cmake-configure", timeout=300)
    run_cmd(["cmake", "--build", str(build_dir), "--parallel", "4"], env=env, cwd=out_dir, label="cmake-build", timeout=600)

    js_bin = build_dir / "nova_p02_shader_container_tests.js"
    stdout = run_cmd(["node", str(js_bin)], env=env, cwd=out_dir, label="run-p02-tests", timeout=180)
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
    profiles = ("NOVA_BACKEND_WEBGL2", "NOVA_BACKEND_VULKAN")
    for profile_macro in profiles:
        run_cmd([
            "em++", *OWN_FLAGS, f"-D{profile_macro}=1", "-fsyntax-only", *inc_probe_flags, str(inc_probe),
        ], env=env, cwd=out_dir, label=f"compile-renderer-inc-{profile_macro}", timeout=180)
    print("P02-RENDERER2D-INC PASS renderer_shader_v2.inc compiled cleanly for WebGL2 and Vulkan", flush=True)

    report = {
        "checkedFiles": sorted(checked_files),
        "package": "P02",
        "profilesVerified": sorted(profiles),
        "standaloneHeaders": sorted(standalone_headers),
        "status": "PASS",
    }
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    (out_dir / "p02_verify_report.json").write_text(report_text, encoding="utf-8")

    print("P02 ALL PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
