"""WebGL2 Runtime2D compilation, linker audit and Node smoke checks."""
import base64
import hashlib
import os
from pathlib import Path
import re
import runpy
import shutil
from typing import Any

from .spine_admission import (
    WEB_SPINE_LIBRARIES, admitted_checkout, check_web_spine_cache, web_spine_receipt,
)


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
    (r"\bDesktopGlyphRasterizer\b", "test-only DesktopGlyphRasterizer symbol"),
    (r"\b\w+ForTest\b", "test-only *ForTest symbol"),
)

SHIPPING_POST_CUTOVER_FORBIDDEN_MAP_PATTERNS: tuple[tuple[str, str], ...] = (
    (r"\bNullDevice\b|libnova_rhi_null", "test-only NullDevice"),
    (r"\bnova_r2d_probe_wasm_ready\b", "retired nova_r2d_probe_wasm_ready symbol"),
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
    forbid_legacy_probe: bool = True,
    official_spine: bool = False,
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
        if forbid_legacy_probe:
            for pat, desc in SHIPPING_POST_CUTOVER_FORBIDDEN_MAP_PATTERNS:
                if re.search(pat, map_text):
                    raise RuntimeError(f"Web runtime-2d Shipping linker map contains {desc}")
    req_libs = [
        "libnova_runtime_2d.a", "libnova_rhi_webgl2.a", "libnova_ui.a",
        "libnova_kernel.a", "libnova_input.a", "libnova_localization.a",
    ]
    # lld identifies an extracted archive member as path/lib.a(member.o):(...).
    # A bare archive name can also occur in a directory or a discarded option.
    for library in WEB_SPINE_LIBRARIES:
        member = re.search(r"(?:^|[\\/\s])" + re.escape(library) + r"\([^()\r\n]+\.o\):", map_text)
        if official_spine and not member:
            raise RuntimeError(f"Web Spine linker map missing extracted member: {library}")
        if not official_spine and library in map_text:
            raise RuntimeError(f"Unexpected Web Spine library while disabled: {library}")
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
    # The pinned host generator also emits an unused, host-width C facade.
    # Share G14's locked selection of the portable Standalone C++ interface.
    selector = Path(__file__).resolve().parents[3] / "engine/modules/dascript/standalone_cpp.py"
    runpy.run_path(str(selector))["select_cpp_api"](gen_h, gen_cpp, dascript_dir)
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
    expected_input_sha = template_vars.get("PROJECT_INPUT_MAP_SHA256", "")
    expected_input_code = template_vars.get("APPLY_PROJECT_INPUT_MAP", "")
    if expected_input_sha:
        if not expected_input_code.strip() or "RuntimeInputMappingPolicy::ExplicitRequired" not in expected_input_code:
            raise RuntimeError(
                "Web runtime-2d template vars declare PROJECT_INPUT_MAP_SHA256 without compiled APPLY_PROJECT_INPUT_MAP"
            )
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
        if dst_name == "main.cpp" and expected_input_sha:
            if expected_input_code not in rendered:
                raise RuntimeError("Rendered Web main.cpp silently dropped APPLY_PROJECT_INPUT_MAP")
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
    spine_vendor_dir: Path | None = None,
) -> dict[str, Any]:
    """Compile the generic engine/runtime_2d WebGL2 + RmlUi (+ interpreter or Nano AOT daScript) WASM shell."""
    official = template_vars.get("PRESENTATION_SPINE_OFFICIAL") == "1"
    if ((template_vars.get("PRESENTATION_SPINE_REQUIRED") == "1" and not official)
            or (official and template_vars.get("PRESENTATION_SPINE_ENABLED") != "1")):
        raise ValueError("Web Spine declaration contradicts official admission")
    vendor = admitted_checkout(spine_vendor_dir, required=official)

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
        f"-DNOVA_ENABLE_SPINE:BOOL={'ON' if vendor else 'OFF'}",
        f"-DNOVA_SPINE_VENDOR_DIR:PATH={vendor.as_posix() if vendor else ''}",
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

    raw_timeout = build_env.get("NOVA_WEB_COMPILE_TIMEOUT") or os.environ.get("NOVA_WEB_COMPILE_TIMEOUT") or "1800"
    try:
        compile_timeout = max(60, int(raw_timeout))
    except ValueError:
        compile_timeout = 1800
    for argv in (
        cfg_argv,
        [cmake, "--build", str(build), "--target", "nova_web_runtime2d", "--parallel", build_env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6"],
    ):
        rc, text = run(argv, cwd=stage, env=build_env, timeout=compile_timeout)
        logs.append(text)
        if rc:
            raise RuntimeError(text[-4000:])
        check_web_spine_cache(build, vendor)
        if vendor and admitted_checkout(spine_vendor_dir, required=True) != vendor:
            raise ValueError("Spine checkout changed during Web build")

    map_audit = audit_web_runtime2d_linker_map(
        build / "nova_web_runtime2d.map",
        is_release=is_release,
        enable_dascript=enable_dascript,
        web_script_profile=web_script_profile,
        official_spine=official,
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
    if vendor:
        meta["spineVendor"] = web_spine_receipt(wasm_sha)
    if aot_info is not None:
        meta["aotCodegen"] = {
            "generatedHBytes": aot_info["generatedHBytes"],
            "generatedCppBytes": aot_info["generatedCppBytes"],
            "generatedCppSha256": aot_info["generatedCppSha256"],
        }
    if template_vars.get("PROJECT_INPUT_MAP_SHA256"):
        meta["inputMap"] = {
            "actionMapSha256": template_vars["PROJECT_INPUT_MAP_SHA256"],
            "compiledCppSha256": hashlib.sha256(
                template_vars.get("APPLY_PROJECT_INPUT_MAP", "").encode("utf-8")
            ).hexdigest(),
        }
    return meta


def smoke_runtime2d_game(
    stage: Path,
    module: str,
    env: dict,
    run,
) -> str:
    """Require the same identity in the packaged host, bootstrap, manifest and WASM."""
    node = shutil.which("node", path=env.get("PATH"))
    if not node:
        raise RuntimeError("Web runtime-2d smoke needs Node.js")
    script = r"""
const fs = require('node:fs');
const boot = JSON.parse(fs.readFileSync('content/bootstrap.pak', 'utf8'));
const manifest = JSON.parse(fs.readFileSync('build-manifest.json', 'utf8'));
for (const field of ['gameId', 'buildId', 'apiSchemaSha256']) {
  if (typeof manifest[field] !== 'string' || !manifest[field] || manifest[field] !== boot[field]) {
    throw Error('bootstrap_identity_mismatch:' + field);
  }
}
const { gameId, buildId, apiSchemaSha256 } = manifest;
if (boot.runtime2d && boot.runtime2d.actionMapJson) {
  const cfg = boot.runtime2d.inputConfig;
  if (!cfg || typeof cfg !== 'object' || cfg.compiledCppSha256 !== boot.runtime2d.actionMapCompiledSha256) {
    throw Error('bootstrap_input_config_mismatch');
  }
}
const host = require('./nova_web_host.js');
const agreement = host.verifyCapabilityAgreement(manifest);
if (!agreement || !agreement.ok) throw Error('host_capability_mismatch:' + JSON.stringify(agreement));

const wasmBytes = fs.readFileSync(process.argv[1]);
if (wasmBytes.length <= 64 || wasmBytes[0] !== 0x00 || wasmBytes[1] !== 0x61 ||
    wasmBytes[2] !== 0x73 || wasmBytes[3] !== 0x6d) {
  throw Error('invalid_wasm_binary:' + wasmBytes.length);
}
new WebAssembly.Module(wasmBytes);

require('./nova_web_runtime2d.js')({ wasmBinary: wasmBytes }).then(m => {
  const requiredExports = [
    '_nova_r2d_verify_runtime_abi',
    '_nova_r2d_init',
    '_nova_r2d_advance_frame',
    '_nova_r2d_render',
    '_nova_r2d_shutdown',
    '_nova_r2d_last_error',
    '_nova_r2d_register_project_png',
    '_nova_r2d_submit_level_read',
    '_nova_r2d_text_state',
    '_nova_r2d_text_edit',
  ];
  for (const sym of requiredExports) {
    if (typeof m[sym] !== 'function') {
      throw Error('missing_runtime_export:' + sym);
    }
  }

  if (typeof m._nova_r2d_probe_wasm_ready === 'function') {
    throw Error('retired_probe_still_exported:_nova_r2d_probe_wasm_ready');
  }
  const pointers = [];
  try {
    for (const str of [gameId, buildId, apiSchemaSha256]) {
      const size = m.lengthBytesUTF8(str) + 1;
      const ptr = m._malloc(size);
      if (!ptr) throw Error('oom');
      pointers.push(ptr);
      m.stringToUTF8(str, ptr, size);
    }
    const ok = m._nova_r2d_verify_runtime_abi(...pointers);
    if (ok !== 1) {
      const err = m.UTF8ToString(m._nova_r2d_last_error());
      throw Error('abi_verify_failed:' + ok + ':' + err);
    }
    // Old 23-argument init exports silently discard extra JS arguments. Exercise
    // the new range checks without creating a canvas or submitting a GPU frame.
    const empty = new Array(23).fill(0);
    const ptr = pointers[0];
    function checkInitRange(args, expected) {
      const result = m._nova_r2d_init(...empty, ...args);
      const error = m.UTF8ToString(m._nova_r2d_last_error());
      if (result !== 0 || error !== expected) {
        throw Error('shader_init_abi_mismatch:' + result + ':' + error);
      }
    }
    const invalid = 'missing or invalid shader package range';
    checkInitRange([], invalid);
    checkInitRange([ptr, 1, 0, 0], invalid);
    checkInitRange([0, 0, ptr, 1], invalid);
    checkInitRange([ptr, 1, ptr, 1], 'invalid init arguments');
    console.log('NOVA_WEB_RUNTIME2D_OK abi=1 game_id=' + gameId);
  } finally {
    for (const ptr of pointers) m._free(ptr);
  }
}).catch(e => { console.error(e); process.exitCode = 1; });
"""
    rc, text = run([node, "-e", script, module], cwd=stage, env=env, timeout=60)
    if rc or not re.search(r"^NOVA_WEB_RUNTIME2D_OK abi=1 game_id=\S+$", text, re.MULTILINE):
        raise RuntimeError(text[-2000:])
    return text.strip()
