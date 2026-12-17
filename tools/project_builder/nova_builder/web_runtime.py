"""WebGL2 Runtime2D compilation, linker audit and Node smoke checks."""
import base64
import hashlib
import os
from pathlib import Path
import re
import shutil
from typing import Any


FORBIDDEN_WEB_MAP_PATTERNS: tuple[tuple[str, str], ...] = (
    (r"\bFT_Init_FreeType\b|\bFT_New_Face\b|\bFT_Load_Glyph\b", "FreeType symbol"),
    (r"(?i)libfreetype|freetype\.(?:a|lib|dll|so)", "FreeType library"),
    (r"(?i)\blunasvg\b|liblunasvg|SVGPlugin", "LunaSVG / SVG plugin"),
    (r"(?i)\brlottie\b|librlottie|LottiePlugin", "rlottie / Lottie plugin"),
    (r"(?i)libnova_animation\.a|engine[/\\]animation", "retired nova_animation module (ADR-0020)"),
    (r"\bSetFaultInjection\b", "test-only fault injection hook"),
)

RELEASE_FORBIDDEN_MAP_PATTERNS: tuple[tuple[str, str], ...] = (
    (r"(?i)\bai_probe\b|libnova_ai_probe", "dev-only ai_probe"),
    (r"(?i)\bdebug_draw\b|libnova_debug_draw", "dev-only debug_draw"),
    (r"\bDebugDraw\b", "dev-only DebugDraw symbol"),
    (r"\bScopedCpuZone\b", "dev-only ScopedCpuZone symbol"),
    (r"(?i)\bmock_platform_sdk\b", "dev-only mock_platform_sdk"),
)

FORBIDDEN_NANO_AOT_COMPILER_SYMBOLS: tuple[str, ...] = (
    "das_yyparse",
    "das2_yyparse",
    "das_yylex",
    "compileDaScript",
    "Module_BuiltIn",
    "simulateProgram",
)

FORBIDDEN_NANO_AOT_LIBRARIES: tuple[str, ...] = (
    "libnova_das_full.a",
    "libnova_runtime_2d_script_das.a",
)


def audit_web_runtime2d_linker_map(
    map_path: Path,
    *,
    is_release: bool = True,
    enable_dascript: bool = True,
    web_script_profile: str = "interpreter",
) -> dict[str, Any]:
    """Audit Web runtime-2d linker map for forbidden dependencies and zero compiler frontend in nano-aot."""
    if not map_path.is_file():
        raise RuntimeError(f"Expected Web runtime-2d linker map not generated: {map_path}")
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    for pat, desc in FORBIDDEN_WEB_MAP_PATTERNS:
        if re.search(pat, map_text):
            raise RuntimeError(f"Web runtime-2d linker map contains forbidden {desc}")
    sample = re.search(r"(?i)\b(?:examples|tests)[/\\]|libnova_\w+_runtime_script\b", map_text)
    if sample:
        raise RuntimeError(f"Web runtime-2d linker map contains forbidden sample coupling ({sample.group()})")
    if is_release:
        for pat, desc in RELEASE_FORBIDDEN_MAP_PATTERNS:
            if re.search(pat, map_text):
                raise RuntimeError(f"Web runtime-2d release linker map contains {desc}")
    req_libs = [
        "libnova_runtime_2d.a", "libnova_rhi_webgl2.a", "libnova_ui.a",
        "libnova_kernel.a", "libnova_input.a", "libnova_localization.a",
    ]
    compiler_hits: dict[str, int] = {}
    if web_script_profile == "nano-aot":
        for bad_lib in FORBIDDEN_NANO_AOT_LIBRARIES:
            if bad_lib in map_text:
                raise RuntimeError(f"Web runtime-2d nano-aot linker map contains forbidden compiler library: {bad_lib}")
        for sym in FORBIDDEN_NANO_AOT_COMPILER_SYMBOLS:
            compiler_hits[sym] = len(re.findall(rf"\b{re.escape(sym)}\b", map_text))
        total_hits = sum(compiler_hits.values())
        if total_hits != 0:
            raise RuntimeError(
                f"Web runtime-2d nano-aot linker map contains daScript compiler frontend symbols: {compiler_hits}"
            )
        req_libs.extend(["libnova_das_nano.a", "libnova_web_runtime2d_nano_aot.a"])
    elif enable_dascript:
        req_libs.append("libnova_runtime_2d_script_das.a")
    for req_lib in req_libs:
        if req_lib not in map_text:
            raise RuntimeError(f"Web runtime-2d linker map missing required library: {req_lib}")
    return {
        "mapFile": map_path.name,
        "mapBytes": map_path.stat().st_size,
        "compilerFrontendSymbolHits": compiler_hits,
        "compilerFrontendSymbolTotalHits": sum(compiler_hits.values()),
    }


def generate_runtime2d_nano_aot_cpp(
    stage_parent: Path,
    script_bytes: bytes,
    dep_paths: dict[str, Path],
    templates_root: Path,
    env: dict,
    run,
    logs: list[str],
) -> dict[str, Any]:
    """Run offline daScript 0.6.6 Standalone AOT compiler (.das -> nova_project_rules.das.{h,cpp})."""
    host_exe = dep_paths.get("das_host_exe")
    dascript_dir = dep_paths.get("dascript")
    if not host_exe or not host_exe.is_file():
        raise RuntimeError(f"Missing daScript AOT host compiler (nova_daslang_host.exe): {host_exe}")
    if not dascript_dir or not (dascript_dir / "utils/aot/main.das").is_file():
        raise RuntimeError(f"Missing daScript utils/aot/main.das under {dascript_dir}")
    module_stub = templates_root / "web/runtime2d_nano_aot_module.das"
    if not module_stub.is_file():
        raise RuntimeError(f"Missing runtime-2d Nano AOT module stub: {module_stub}")

    aot_stage = stage_parent / "web-runtime2d-aot-stage"
    aot_gen = stage_parent / "web-runtime2d-aot-gen"
    for d in (aot_stage, aot_gen):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)

    shutil.copyfile(module_stub, aot_stage / "nova_runtime2d.das")
    rules_das = aot_stage / "nova_project_rules.das"
    rules_das.write_bytes(script_bytes)

    argv = [
        str(host_exe),
        "utils/aot/main.das",
        "--",
        "-cross_platform",
        "-ctx",
        rules_das.as_posix(),
        f"{aot_gen.as_posix()}/",
    ]
    rc, text = run(argv, cwd=dascript_dir, env=env, timeout=180)
    logs.append(f"Nano AOT codegen rc={rc}\n{text}")
    if rc != 0:
        raise RuntimeError(f"daScript Nano AOT compilation failed (rc={rc}): {text[-3000:]}")

    gen_h = aot_gen / "nova_project_rules.das.h"
    gen_cpp = aot_gen / "nova_project_rules.das.cpp"
    if not gen_h.is_file() or not gen_cpp.is_file():
        raise RuntimeError(f"daScript Nano AOT compiler did not emit nova_project_rules.das.{{h,cpp}}: {text[-2000:]}")
    h_text = gen_h.read_text(encoding="utf-8", errors="replace")
    if "on_step" not in h_text:
        raise RuntimeError("daScript Nano AOT script must export def on_step(var ctx: Runtime2DStepCtx)")
    return {
        "genDir": aot_gen,
        "generatedHBytes": gen_h.stat().st_size,
        "generatedCppBytes": gen_cpp.stat().st_size,
        "generatedCppSha256": hashlib.sha256(gen_cpp.read_bytes()).hexdigest(),
    }


def toolchain_env(env: dict) -> dict:
    if not env.get("NOVA_TOOLCHAIN_ROOT"):
        return env
    root = Path(env["NOVA_TOOLCHAIN_ROOT"]).resolve()
    sdk = root / "emsdk"
    paths = [root, sdk / "install/emscripten", sdk / "install/bin"]
    return dict(env, PATH=os.pathsep.join([*(str(p) for p in paths), env["PATH"]]),
                EM_CONFIG=str(sdk / ".emscripten"))


def render_runtime2d_cpp_templates(
    tpl_web: Path,
    dst_dir: Path,
    template_vars: dict[str, str],
    *,
    web_script_profile: str = "interpreter",
) -> list[Path]:
    """Render Web runtime-2d CMake/C++ templates and verify zero unresolved placeholders."""
    dst_dir.mkdir(parents=True, exist_ok=True)
    render_pairs = [
        ("runtime2d_CMakeLists.txt.tmpl", "CMakeLists.txt"),
        ("runtime2d_main.cpp.tmpl", "main.cpp"),
    ]
    if web_script_profile == "nano-aot":
        render_pairs.extend([
            ("runtime2d_nano_aot_host.hpp.tmpl", "runtime2d_nano_aot_host.hpp"),
            ("runtime2d_nano_aot_host.cpp.tmpl", "runtime2d_nano_aot_host.cpp"),
        ])
    written: list[Path] = []
    for src_name, dst_name in render_pairs:
        src_file = tpl_web / src_name
        if not src_file.is_file():
            raise RuntimeError(f"Missing runtime-2d web template: {src_file}")
        rendered = src_file.read_text(encoding="utf-8")
        for key, value in template_vars.items():
            rendered = rendered.replace("{{" + key + "}}", value)
        unresolved = sorted(set(re.findall(r"\{\{[A-Z0-9_]+\}\}", rendered)))
        if unresolved:
            raise RuntimeError(f"Unresolved template placeholders in {src_name}: {unresolved}")
        out_path = dst_dir / dst_name
        out_path.write_text(rendered, encoding="utf-8", newline="\n")
        written.append(out_path)
    return written


def compile_runtime2d_game(
    stage: Path,
    module: str,
    env: dict,
    run,
    logs: list[str],
    dep_paths: dict[str, Path],
    template_vars: dict[str, str],
    *,
    templates_root: Path,
    is_release: bool = True,
    enable_dascript: bool = True,
    web_script_profile: str = "interpreter",
    aot_script_bytes: bytes | None = None,
) -> dict[str, Any]:
    """Compile the generic engine/runtime_2d WebGL2 + RmlUi (+ interpreter or Nano AOT daScript) WASM shell."""
    def tool(name: str) -> str:
        exe = shutil.which(name, path=env["PATH"])
        if not exe:
            raise RuntimeError(f"Web runtime-2d export needs {name} on PATH")
        return exe

    aot_info: dict[str, Any] | None = None
    if web_script_profile == "nano-aot":
        if not aot_script_bytes:
            raise RuntimeError("Web runtime-2d nano-aot profile requires non-empty .das script source bytes")
        aot_info = generate_runtime2d_nano_aot_cpp(
            stage.parent, aot_script_bytes, dep_paths, templates_root, env, run, logs
        )

    cmake = tool("cmake")
    ninja = Path(tool("ninja"))
    em_dir = Path(tool("em++")).resolve().parent
    toolchain = em_dir / "cmake/Modules/Platform/Emscripten.cmake"
    if not toolchain.is_file():
        raise RuntimeError("Emscripten.cmake missing from em++ installation")

    build_env = dict(env)
    if not build_env.get("EM_CACHE"):
        em_cache = stage.parent / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        seed_cache = em_dir / "cache"
        if not (em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
            shutil.copytree(seed_cache, em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock"))
        build_env["EM_CACHE"] = str(em_cache)

    tpl_web = templates_root / "web"
    src_dir = stage.parent / "web-runtime2d-src"
    if src_dir.exists():
        shutil.rmtree(src_dir)
    render_runtime2d_cpp_templates(tpl_web, src_dir, template_vars, web_script_profile=web_script_profile)

    repo_root = Path(__file__).resolve().parents[3]
    build = stage.parent / "web-runtime2d-build"
    build_profile = template_vars.get("PROFILE", "release-2d-web-static" if is_release else "dev-desktop")
    cfg_argv = [
        cmake, "-S", str(src_dir), "-B", str(build), "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
        f"-DCMAKE_MAKE_PROGRAM={ninja.as_posix()}",
        f"-DCMAKE_BUILD_TYPE={'MinSizeRel' if web_script_profile == 'nano-aot' else 'Release'}",
        f"-DNOVA_ENGINE_ROOT={repo_root.as_posix()}",
        f"-DNOVA_BUILD_PROFILE={build_profile}",
        f"-DNOVA_WEB_SCRIPT_PROFILE={web_script_profile}",
        f"-DNOVA_RUNTIME_2D_ENABLE_DASCRIPT={'ON' if (enable_dascript and web_script_profile == 'interpreter') else 'OFF'}",
        f"-DRMLUI_SOURCE_DIR={dep_paths['rmlui'].as_posix()}",
    ]
    if web_script_profile == "nano-aot":
        assert aot_info is not None
        cfg_argv.extend([
            f"-DDASCRIPT_DIR={dep_paths['dascript'].as_posix()}",
            f"-DNOVA_AOT_GEN_DIR={aot_info['genDir'].as_posix()}",
            f"-DNOVA_DAS_NANO_ARCHIVE={dep_paths['das_nano_archive'].as_posix()}",
        ])
    elif enable_dascript:
        cfg_argv.append(f"-DDASCRIPT_DIR={dep_paths['dascript'].as_posix()}")
        if dep_paths.get("das_wasm_archive"):
            cfg_argv.append(f"-DNOVA_DAS_ARCHIVE_DIR={dep_paths['das_wasm_archive'].as_posix()}")

    for argv in (
        cfg_argv,
        [cmake, "--build", str(build), "--target", "nova_web_runtime2d", "--parallel", build_env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6"],
    ):
        rc, text = run(argv, cwd=stage, env=build_env, timeout=900)
        logs.append(text)
        if rc:
            raise RuntimeError(text[-4000:])

    map_audit = audit_web_runtime2d_linker_map(
        build / "nova_web_runtime2d.map",
        is_release=is_release,
        enable_dascript=enable_dascript,
        web_script_profile=web_script_profile,
    )

    glue = build / "nova_web_runtime2d.js"
    wasm = build / "nova_web_runtime2d.wasm"
    shutil.copyfile(glue, stage / glue.name)
    shutil.copyfile(wasm, stage / module)

    host = stage / "nova_web_host.js"
    text = host.read_text(encoding="utf-8")
    marker = "const NOVA_WEB_EXECUTABLE = null;"
    if text.count(marker) != 1:
        raise RuntimeError("Web runtime-2d template is missing the executable slot")
    glue_bytes = glue.read_bytes()
    wasm_bytes = wasm.read_bytes()
    integrity = base64.b64encode(hashlib.sha256(glue_bytes).digest()).decode("ascii")
    glue_sha = hashlib.sha256(glue_bytes).hexdigest()
    wasm_sha = hashlib.sha256(wasm_bytes).hexdigest()
    host.write_text(
        text.replace(
            marker,
            "const NOVA_WEB_EXECUTABLE = Object.freeze({"
            f"integrity:'sha256-{integrity}',glueSha256:'{glue_sha}',"
            f"sha256:'{wasm_sha}'"
            "});",
        ),
        encoding="utf-8",
        newline="\n",
    )
    meta: dict[str, Any] = {
        "linkMapEvidence": "verified_linker_map",
        "linkerMapAudit": map_audit,
        "wasmBytes": len(wasm_bytes),
        "glueBytes": len(glue_bytes),
    }
    if aot_info is not None:
        meta["aotCodegen"] = {
            "generatedHBytes": aot_info["generatedHBytes"],
            "generatedCppBytes": aot_info["generatedCppBytes"],
            "generatedCppSha256": aot_info["generatedCppSha256"],
        }
    return meta


def smoke_runtime2d_game(stage: Path, module: str, env: dict, run) -> str:
    node = shutil.which("node", path=env["PATH"])
    if not node:
        raise RuntimeError("Web runtime-2d smoke needs Node.js")
    script = r"""
const fs = require('node:fs');
const boot = JSON.parse(fs.readFileSync('content/bootstrap.pak', 'utf8'));
const scriptAsset = boot.deliveryAssets && boot.deliveryAssets.script;
const dasText = scriptAsset ? fs.readFileSync(scriptAsset.path, 'utf8') : '';
const gameId = String(boot.gameId || 'nova_game');
require('./nova_web_runtime2d.js')({ wasmBinary: fs.readFileSync(process.argv[1]) }).then(m => {
  const gLen = m.lengthBytesUTF8(gameId);
  const gPtr = m._malloc(gLen + 1);
  const dLen = dasText ? m.lengthBytesUTF8(dasText) : 0;
  const dPtr = dasText ? m._malloc(dLen + 1) : 0;
  if (!gPtr || (dasText && !dPtr)) throw Error('oom');
  try {
    m.stringToUTF8(gameId, gPtr, gLen + 1);
    if (dasText) m.stringToUTF8(dasText, dPtr, dLen + 1);
    const ticks = m._nova_r2d_probe_wasm_ready(gPtr, dPtr, dLen);
    if (ticks <= 0) {
      const err = m.UTF8ToString(m._nova_r2d_last_error());
      throw Error('probe_failed:' + ticks + ':' + err);
    }
    console.log('NOVA_WEB_RUNTIME2D_OK ticks=' + ticks + ' game_id=' + gameId);
  } finally {
    if (dPtr) m._free(dPtr);
    m._free(gPtr);
  }
}).catch(e => { console.error(e); process.exitCode = 1; });
"""
    rc, text = run([node, "-e", script, module], cwd=stage, env=env, timeout=60)
    if rc or "NOVA_WEB_RUNTIME2D_OK" not in text:
        raise RuntimeError(text[-2000:])
    return text.strip()
