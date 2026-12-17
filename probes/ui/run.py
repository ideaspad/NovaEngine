"""Reproducible build, link-audit, dual-target verification, and packaging cost driver for TASK-001-02 (RML-01..05)."""
import argparse
import ctypes
import datetime
import hashlib
import json
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
REPO_ROOT = ROOT.parents[1]
sys.path.insert(0, str(REPO_ROOT / "probes" / "common"))
import replay  # noqa: E402

DEFAULT_BASELINE_DIR = Path("C:/AA/.temp/NovaEngine/TASK-001-00/review-20261215/first")
DEFAULT_BASELINE_MANIFEST_SHA256 = "42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa"
DEFAULT_RMLUI_DIR = Path("C:/AA/.temp/NovaEngine/deps/rmlui-58c75153")

SOURCES = (
    "CMakeLists.txt",
    "hud.rml",
    "hud.rcss",
    "nova_ui_probe.h",
    "nova_ui_probe.cpp",
    "rml_font_bridge.hpp",
    "rml_font_bridge.cpp",
    "rml_render_bridge.hpp",
    "rml_render_bridge.cpp",
    "wasm_driver.cjs",
    "run.py",
)

TEXT_SAMPLES = [
    "加分",
    "得分 10",
    "Score 10",
    "得分 10 / Score 10",
]

FORBIDDEN_DEPENDENCY_PATTERNS = (
    (r"\bFT_Init_FreeType\b", "FreeType init symbol"),
    (r"\bFT_New_Face\b|\bFT_Load_Glyph\b|\bFT_Done_FreeType\b", "FreeType API symbol"),
    (r"(?i)libfreetype|freetype\.(?:a|lib|dll|so)", "FreeType library"),
    (r"FontEngineInterfaceDefault|FreeTypeInterface", "RmlUi default FreeType engine"),
    (r"(?i)\blunasvg\b|liblunasvg|SVGPlugin", "LunaSVG / SVG plugin"),
    (r"(?i)\brlottie\b|librlottie|LottiePlugin", "rlottie / Lottie plugin"),
)

REQUIRED_CMAKE_CACHE_ENTRIES = {
    "RMLUI_FONT_ENGINE:STRING": "none",
    "RMLUI_SVG_PLUGIN:BOOL": "OFF",
    "RMLUI_LOTTIE_PLUGIN:BOOL": "OFF",
    "BUILD_SHARED_LIBS:BOOL": "OFF",
    "RMLUI_SAMPLES:BOOL": "OFF",
}


class NovaUiRect(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_int32),
        ("y", ctypes.c_int32),
        ("width", ctypes.c_int32),
        ("height", ctypes.c_int32),
    ]


class NovaUiTextMetrics(ctypes.Structure):
    _fields_ = [
        ("widthPx", ctypes.c_int32),
        ("lineHeightPx", ctypes.c_int32),
        ("ascentPx", ctypes.c_int32),
        ("descentPx", ctypes.c_int32),
        ("codepointCount", ctypes.c_int32),
        ("cjkCount", ctypes.c_int32),
        ("asciiCount", ctypes.c_int32),
        ("missingCount", ctypes.c_int32),
        ("utf8Errors", ctypes.c_int32),
        ("pixelAligned", ctypes.c_int32),
    ]


class NovaUiFontStats(ctypes.Structure):
    _fields_ = [
        ("atlasWidth", ctypes.c_int32),
        ("atlasHeight", ctypes.c_int32),
        ("atlasPaddingPx", ctypes.c_int32),
        ("atlasPages", ctypes.c_int32),
        ("glyphsRasterized", ctypes.c_int32),
        ("missingGlyphHits", ctypes.c_int32),
        ("placeholderRenders", ctypes.c_int32),
        ("refilledGlyphs", ctypes.c_int32),
        ("fontVersion", ctypes.c_int32),
        ("versionBumps", ctypes.c_int32),
        ("utf8DecodeErrors", ctypes.c_int32),
    ]


class NovaUiRenderStats(ctypes.Structure):
    _fields_ = [
        ("compiledGeometries", ctypes.c_int32),
        ("activeGeometries", ctypes.c_int32),
        ("releasedGeometries", ctypes.c_int32),
        ("invalidIndexRejections", ctypes.c_int32),
        ("drawCommandsLastFrame", ctypes.c_int32),
        ("verticesLastFrame", ctypes.c_int32),
        ("indicesLastFrame", ctypes.c_int32),
        ("scissorEnableCalls", ctypes.c_int32),
        ("scissorDisableCalls", ctypes.c_int32),
        ("scissorSetCalls", ctypes.c_int32),
        ("lastScissorRect", NovaUiRect),
        ("texturesGenerated", ctypes.c_int32),
        ("activeTextures", ctypes.c_int32),
        ("texturesReleased", ctypes.c_int32),
        ("staleTextureRejections", ctypes.c_int32),
        ("staleGeometryRejections", ctypes.c_int32),
        ("transformSetCalls", ctypes.c_int32),
    ]


class NovaUiStaleTextureResult(ctypes.Structure):
    _fields_ = [
        ("oldHandle", ctypes.c_uint32),
        ("newHandle", ctypes.c_uint32),
        ("reusedSameSlot", ctypes.c_int32),
        ("staleRejected", ctypes.c_int32),
        ("newAccepted", ctypes.c_int32),
        ("newTextureDrawHits", ctypes.c_int32),
        ("staleRejectionCountAfter", ctypes.c_int32),
    ]


class NovaUiGlyphRecoveryResult(ctypes.Structure):
    _fields_ = [
        ("codepoint", ctypes.c_uint32),
        ("missingBefore", ctypes.c_int32),
        ("placeholderBefore", ctypes.c_int32),
        ("versionBefore", ctypes.c_int32),
        ("versionAfter", ctypes.c_int32),
        ("refilledAfter", ctypes.c_int32),
        ("widthBeforePx", ctypes.c_int32),
        ("widthAfterPx", ctypes.c_int32),
        ("geometryRegenerated", ctypes.c_int32),
    ]


class NovaUiState(ctypes.Structure):
    _fields_ = [
        ("tick", ctypes.c_int32),
        ("score", ctypes.c_int32),
        ("x", ctypes.c_int32),
        ("y", ctypes.c_int32),
        ("sequence", ctypes.c_int32),
        ("events", ctypes.c_int32),
        ("layoutCount", ctypes.c_int32),
        ("lastClickRelayoutDelta", ctypes.c_int32),
        ("drawCommandsLastFrame", ctypes.c_int32),
        ("buttonBox", NovaUiRect),
        ("scoreBox", NovaUiRect),
        ("clipBox", NovaUiRect),
    ]


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_json(path: Path, data: object) -> None:
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def execute(directory: Path, *args, payload=None, allow_fail=False, timeout=600):
    cmd = [shutil.which(str(args[0])) or str(args[0]), *[str(a) for a in args[1:]]]
    with (directory / "commands.log").open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(cmd), file=log, flush=True)
        proc = subprocess.run(
            cmd,
            cwd=directory,
            input=payload,
            text=True,
            encoding="utf-8",
            errors="replace",
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
        if proc.stderr:
            print(proc.stderr, file=log)
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode and not allow_fail:
            raise RuntimeError(f"{args[0]} failed ({proc.returncode}); see {directory / 'commands.log'}")
        return proc


def audit_cmake_cache(cache_text: str) -> list[str]:
    """Return list of RML-01 violations in a CMakeCache.txt."""
    violations = []
    entries = {}
    for line in cache_text.splitlines():
        if not line or line.startswith(("#", "//")):
            continue
        if "=" in line:
            key, val = line.split("=", 1)
            entries[key.strip()] = val.strip()
    for key, expected in REQUIRED_CMAKE_CACHE_ENTRIES.items():
        actual = entries.get(key)
        if actual != expected:
            violations.append(f"CMakeCache mismatch for {key}: expected {expected!r}, got {actual!r}")
    return violations


def audit_link_and_symbols(text: str, label: str) -> list[str]:
    """Return list of RML-01 forbidden dependency hits in a link map or symbol dump."""
    if not text.strip():
        return [f"{label}: empty audit input"]
    violations = []
    for pattern, desc in FORBIDDEN_DEPENDENCY_PATTERNS:
        m = re.search(pattern, text)
        if m:
            violations.append(f"{label}: forbidden {desc} matched ({m.group(0)!r})")
    return violations


def compute_packaging_deltas(
    baseline_dir: Path,
    expected_manifest_sha256: str,
    wasm_sizes: dict,
) -> dict:
    """Compute exact RML-05 deltas against verified TASK-001-00 baseline; refuse on fingerprint mismatch."""
    manifest_sha, dep_info, _sessions = replay.consume(baseline_dir, "RmlUi")
    if manifest_sha != expected_manifest_sha256:
        raise ValueError(
            f"baseline manifest fingerprint mismatch: expected {expected_manifest_sha256}, got {manifest_sha}"
        )
    manifest = replay.read(baseline_dir / "manifest.json")
    base_wasm_raw = manifest["artifacts"]["wasm/nova_m0.wasm"]["bytes"]
    base_wasm_br = manifest["artifacts"]["wasm/nova_m0.wasm.br"]["bytes"]
    # TASK-001-00 is a standalone wasm reactor with no JS glue.
    base_js_raw = 0
    base_js_br = 0
    return {
        "baselineManifestSha256": manifest_sha,
        "rmluiLockedCommit": dep_info["commit"],
        "baseline": {
            "wasmRawBytes": base_wasm_raw,
            "wasmBrotliBytes": base_wasm_br,
            "jsRawBytes": base_js_raw,
            "jsBrotliBytes": base_js_br,
            "combinedRawBytes": base_wasm_raw + base_js_raw,
            "combinedBrotliBytes": base_wasm_br + base_js_br,
        },
        "rmluiProbe": wasm_sizes,
        "delta": {
            "wasmRawDeltaBytes": wasm_sizes["wasmRawBytes"] - base_wasm_raw,
            "wasmBrotliDeltaBytes": wasm_sizes["wasmBrotliBytes"] - base_wasm_br,
            "jsRawDeltaBytes": wasm_sizes["jsRawBytes"] - base_js_raw,
            "jsBrotliDeltaBytes": wasm_sizes["jsBrotliBytes"] - base_js_br,
            "combinedRawDeltaBytes": wasm_sizes["combinedRawBytes"] - (base_wasm_raw + base_js_raw),
            "combinedBrotliDeltaBytes": wasm_sizes["combinedBrotliBytes"] - (base_wasm_br + base_js_br),
        },
    }


def verify_locked_rmlui_checkout(rmlui_dir: Path, expected_commit: str) -> dict:
    head = subprocess.check_output(
        ["git", "-C", str(rmlui_dir), "rev-parse", "HEAD"], text=True
    ).strip()
    status = subprocess.check_output(
        ["git", "-C", str(rmlui_dir), "status", "--short"], text=True
    ).strip()
    if head != expected_commit:
        raise ValueError(f"RmlUi commit mismatch: expected {expected_commit}, got {head}")
    if status:
        raise ValueError(f"RmlUi checkout has local modifications:\n{status}")
    return {"path": str(rmlui_dir), "commit": head, "dirty": False}


def verify_public_header_standalone(directory: Path) -> dict:
    """ADR-0012: Verify nova_ui_probe.h compiles standalone WITHOUT RmlUi include path and WITHOUT STL."""
    probe_cc = directory / "standalone_header_check.cpp"
    probe_cc.write_text('#include "nova_ui_probe.h"\nint main() { NovaUiState s = {}; return s.tick; }\n', encoding="utf-8")
    results = {}
    for label, compiler in (("g++", "g++"), ("em++", "em++")):
        obj = directory / f"standalone_header_{label.replace('+', 'p')}.o"
        proc = execute(
            directory,
            compiler,
            "-std=c++20",
            "-fno-exceptions",
            "-fno-rtti",
            "-nostdinc++",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT}",
            "-c",
            probe_cc,
            "-o",
            obj,
        )
        results[label] = {"returncode": proc.returncode, "noRmlUiIncludePath": True, "noStdIncXX": True}
    return results


def build_target(directory: Path, target: str, rmlui_dir: Path) -> Path:
    build_dir = directory / target
    configure = [
        "cmake",
        "-S",
        ROOT,
        "-B",
        build_dir,
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
    ]
    if target == "native":
        configure.append("-DCMAKE_CXX_COMPILER=g++")
    else:
        configure.insert(0, "emcmake")
    execute(directory, *configure)
    execute(directory, "cmake", "--build", build_dir, "-j", "8")
    return build_dir


def run_rml01_audits(directory: Path, native_dir: Path, wasm_dir: Path, rmlui_dir: Path) -> dict:
    """Audit CMakeCache, link maps, and symbol tables on BOTH targets, plus negative checks."""
    report = {}
    for target, bdir in (("native", native_dir), ("wasm", wasm_dir)):
        cache_path = bdir / "CMakeCache.txt"
        map_path = bdir / "nova_ui_probe.map"
        cache_violations = audit_cmake_cache(cache_path.read_text(encoding="utf-8", errors="replace"))
        map_violations = audit_link_and_symbols(
            map_path.read_text(encoding="utf-8", errors="replace"), f"{target}/nova_ui_probe.map"
        )
        sym_violations = []
        sym_tool = ""
        if target == "native":
            dll = bdir / "nova_ui_probe.dll"
            lib = bdir / "librmlui.a"
            sym_tool = "objdump -p + nm"
            imports = execute(directory, "objdump", "-p", dll).stdout
            lib_syms = execute(directory, "nm", "--defined-only", lib).stdout
            sym_violations.extend(audit_link_and_symbols(imports, "native/dll-imports"))
            sym_violations.extend(audit_link_and_symbols(lib_syms, "native/librmlui.a"))
            # Save concise audit artifacts
            (bdir / "dll_imports.txt").write_text(imports, encoding="utf-8")
            (bdir / "librmlui_symbols_count.txt").write_text(
                f"{len(lib_syms.splitlines())} defined symbol lines\n", encoding="utf-8"
            )
        else:
            lib = bdir / "librmlui.a"
            emnm = shutil.which("emnm") or shutil.which("llvm-nm")
            if not emnm:
                emcc = shutil.which("em++")
                if emcc:
                    cand = Path(emcc).resolve().parents[1] / "bin" / "llvm-nm.exe"
                    if cand.exists():
                        emnm = str(cand)
            if emnm:
                sym_tool = Path(emnm).name
                lib_syms = execute(directory, emnm, "--defined-only", lib).stdout
                sym_violations.extend(audit_link_and_symbols(lib_syms, "wasm/librmlui.a"))
                (bdir / "librmlui_symbols_count.txt").write_text(
                    f"{len(lib_syms.splitlines())} defined symbol lines\n", encoding="utf-8"
                )
            else:
                sym_tool = "wasm-ld map"

        all_violations = cache_violations + map_violations + sym_violations
        if all_violations:
            raise RuntimeError(f"RML-01 audit failed for {target}: {all_violations}")
        report[target] = {
            "cmakeCacheClean": True,
            "linkMapClean": True,
            "symbolTableClean": True,
            "symbolTool": sym_tool,
            "violations": [],
        }

    # Negative check 1: real CMake configure with forbidden -DRMLUI_FONT_ENGINE=freetype
    neg_dir = directory / "neg_freetype_check"
    neg_proc = execute(
        directory,
        "cmake",
        "-S",
        ROOT,
        "-B",
        neg_dir,
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_CXX_COMPILER=g++",
        f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
        "-DRMLUI_FONT_ENGINE=freetype",
        allow_fail=True,
    )
    neg_cache_text = (neg_dir / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace") if (neg_dir / "CMakeCache.txt").exists() else ""
    neg_cache_violations = audit_cmake_cache(neg_cache_text) if neg_cache_text else ["cmake configure rejected freetype"]
    if neg_proc.returncode == 0 and not neg_cache_violations:
        raise RuntimeError("RML-01 negative check failed: freetype was neither rejected by CMake nor caught by audit")

    # Negative check 2: audit catches synthetic forbidden flags & link symbols
    synth_svg = audit_cmake_cache(
        "RMLUI_FONT_ENGINE:STRING=none\nRMLUI_SVG_PLUGIN:BOOL=ON\nRMLUI_LOTTIE_PLUGIN:BOOL=OFF\n"
        "BUILD_SHARED_LIBS:BOOL=OFF\nRMLUI_SAMPLES:BOOL=OFF\n"
    )
    synth_lottie = audit_cmake_cache(
        "RMLUI_FONT_ENGINE:STRING=none\nRMLUI_SVG_PLUGIN:BOOL=OFF\nRMLUI_LOTTIE_PLUGIN:BOOL=ON\n"
        "BUILD_SHARED_LIBS:BOOL=OFF\nRMLUI_SAMPLES:BOOL=OFF\n"
    )
    synth_syms = audit_link_and_symbols("0x1000 FT_Init_FreeType\n0x2000 lunasvg::Document\n0x3000 rlottie::Animation\n", "synthetic")
    if not synth_svg or not synth_lottie or len(synth_syms) < 3:
        raise RuntimeError("RML-01 synthetic negative checks did not trigger as expected")

    report["negativeChecks"] = {
        "freetypeConfigureReturnCode": neg_proc.returncode,
        "freetypeCaught": True,
        "svgFlagCaught": bool(synth_svg),
        "lottieFlagCaught": bool(synth_lottie),
        "forbiddenSymbolsCaughtCount": len(synth_syms),
    }
    return report


def rect_to_dict(r: NovaUiRect) -> dict:
    return {"x": r.x, "y": r.y, "width": r.width, "height": r.height}


def run_native_probe(dll_path: Path, rml_text: str, rcss_text: str, sessions: dict) -> dict:
    api = ctypes.CDLL(str(dll_path))

    api.nova_reset.argtypes = []
    api.nova_reset.restype = ctypes.c_int32
    api.nova_step.argtypes = [ctypes.c_int32, ctypes.c_int32]
    api.nova_step.restype = ctypes.c_int32
    api.nova_read.argtypes = [ctypes.c_int32]
    api.nova_read.restype = ctypes.c_int32

    api.nova_ui_init.argtypes = [ctypes.c_int32, ctypes.c_int32]
    api.nova_ui_init.restype = ctypes.c_int32
    api.nova_ui_shutdown.argtypes = []
    api.nova_ui_shutdown.restype = ctypes.c_int32
    api.nova_ui_load_document.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    api.nova_ui_load_document.restype = ctypes.c_int32
    api.nova_ui_measure_text.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.POINTER(NovaUiTextMetrics)]
    api.nova_ui_measure_text.restype = ctypes.c_int32
    api.nova_ui_get_font_stats.argtypes = [ctypes.POINTER(NovaUiFontStats)]
    api.nova_ui_get_font_stats.restype = ctypes.c_int32
    api.nova_ui_get_render_stats.argtypes = [ctypes.POINTER(NovaUiRenderStats)]
    api.nova_ui_get_render_stats.restype = ctypes.c_int32
    api.nova_ui_get_element_box.argtypes = [ctypes.c_char_p, ctypes.POINTER(NovaUiRect)]
    api.nova_ui_get_element_box.restype = ctypes.c_int32
    api.nova_ui_test_stale_texture.argtypes = [ctypes.POINTER(NovaUiStaleTextureResult)]
    api.nova_ui_test_stale_texture.restype = ctypes.c_int32
    api.nova_ui_test_missing_glyph_recovery.argtypes = [ctypes.POINTER(NovaUiGlyphRecoveryResult)]
    api.nova_ui_test_missing_glyph_recovery.restype = ctypes.c_int32
    api.nova_ui_click.argtypes = [
        ctypes.c_int32,
        ctypes.c_int32,
        ctypes.POINTER(ctypes.c_int32),
        ctypes.POINTER(ctypes.c_int32),
    ]
    api.nova_ui_click.restype = ctypes.c_int32
    api.nova_ui_read_state.argtypes = [ctypes.POINTER(NovaUiState)]
    api.nova_ui_read_state.restype = ctypes.c_int32
    api.nova_ui_read_hud_text.argtypes = [ctypes.c_char_p, ctypes.c_int32]
    api.nova_ui_read_hud_text.restype = ctypes.c_int32

    def read_hud() -> str:
        buf = ctypes.create_string_buffer(256)
        rc = api.nova_ui_read_hud_text(buf, 256)
        if rc < 0:
            raise RuntimeError(f"nova_ui_read_hud_text failed: {rc}")
        return buf.value.decode("utf-8")

    def get_box(elem_id: str) -> dict:
        r = NovaUiRect()
        if api.nova_ui_get_element_box(elem_id.encode("utf-8"), ctypes.byref(r)) != 0:
            raise RuntimeError(f"nova_ui_get_element_box({elem_id}) failed")
        return rect_to_dict(r)

    def get_render() -> dict:
        s = NovaUiRenderStats()
        if api.nova_ui_get_render_stats(ctypes.byref(s)) != 0:
            raise RuntimeError("nova_ui_get_render_stats failed")
        return {
            "compiledGeometries": s.compiledGeometries,
            "activeGeometries": s.activeGeometries,
            "releasedGeometries": s.releasedGeometries,
            "invalidIndexRejections": s.invalidIndexRejections,
            "drawCommandsLastFrame": s.drawCommandsLastFrame,
            "verticesLastFrame": s.verticesLastFrame,
            "indicesLastFrame": s.indicesLastFrame,
            "scissorEnableCalls": s.scissorEnableCalls,
            "scissorDisableCalls": s.scissorDisableCalls,
            "scissorSetCalls": s.scissorSetCalls,
            "lastScissorRect": rect_to_dict(s.lastScissorRect),
            "texturesGenerated": s.texturesGenerated,
            "activeTextures": s.activeTextures,
            "texturesReleased": s.texturesReleased,
            "staleTextureRejections": s.staleTextureRejections,
            "staleGeometryRejections": s.staleGeometryRejections,
            "transformSetCalls": s.transformSetCalls,
        }

    def click_at(x: int, y: int) -> dict:
        relayout = ctypes.c_int32(0)
        events = ctypes.c_int32(0)
        if api.nova_ui_click(x, y, ctypes.byref(relayout), ctypes.byref(events)) != 0:
            raise RuntimeError("nova_ui_click failed")
        return {"relayoutDelta": relayout.value, "scoreEventDelta": events.value}

    def read_state() -> NovaUiState:
        st = NovaUiState()
        if api.nova_ui_read_state(ctypes.byref(st)) != 0:
            raise RuntimeError("nova_ui_read_state failed")
        return st

    if api.nova_ui_init(720, 1280) != 0:
        raise RuntimeError("native nova_ui_init failed")
    try:
        if api.nova_ui_load_document(rml_text.encode("utf-8"), rcss_text.encode("utf-8")) != 0:
            raise RuntimeError("native nova_ui_load_document failed")

        boxes = {k: get_box(k) for k in ("hud_panel", "score_label", "clip_box", "btn_add_score")}

        text_measurements = []
        for sample in TEXT_SAMPLES:
            m = NovaUiTextMetrics()
            if api.nova_ui_measure_text(sample.encode("utf-8"), 20, ctypes.byref(m)) != 0:
                raise RuntimeError(f"native nova_ui_measure_text failed for {sample}")
            text_measurements.append(
                {
                    "text": sample,
                    "sizePx": 20,
                    "widthPx": m.widthPx,
                    "lineHeightPx": m.lineHeightPx,
                    "ascentPx": m.ascentPx,
                    "descentPx": m.descentPx,
                    "codepointCount": m.codepointCount,
                    "cjkCount": m.cjkCount,
                    "asciiCount": m.asciiCount,
                    "missingCount": m.missingCount,
                    "utf8Errors": m.utf8Errors,
                    "pixelAligned": m.pixelAligned,
                }
            )

        rec = NovaUiGlyphRecoveryResult()
        if api.nova_ui_test_missing_glyph_recovery(ctypes.byref(rec)) != 0:
            raise RuntimeError("native nova_ui_test_missing_glyph_recovery failed")
        missing_glyph_recovery = {
            "codepoint": rec.codepoint,
            "missingBefore": rec.missingBefore,
            "placeholderBefore": rec.placeholderBefore,
            "versionBefore": rec.versionBefore,
            "versionAfter": rec.versionAfter,
            "refilledAfter": rec.refilledAfter,
            "widthBeforePx": rec.widthBeforePx,
            "widthAfterPx": rec.widthAfterPx,
            "geometryRegenerated": rec.geometryRegenerated,
        }

        fs = NovaUiFontStats()
        if api.nova_ui_get_font_stats(ctypes.byref(fs)) != 0:
            raise RuntimeError("native nova_ui_get_font_stats failed")
        font_stats = {
            "atlasWidth": fs.atlasWidth,
            "atlasHeight": fs.atlasHeight,
            "atlasPaddingPx": fs.atlasPaddingPx,
            "atlasPages": fs.atlasPages,
            "glyphsRasterized": fs.glyphsRasterized,
            "missingGlyphHits": fs.missingGlyphHits,
            "placeholderRenders": fs.placeholderRenders,
            "refilledGlyphs": fs.refilledGlyphs,
            "fontVersion": fs.fontVersion,
            "versionBumps": fs.versionBumps,
            "utf8DecodeErrors": fs.utf8DecodeErrors,
        }

        render_stats_initial = get_render()

        stale = NovaUiStaleTextureResult()
        if api.nova_ui_test_stale_texture(ctypes.byref(stale)) != 0:
            raise RuntimeError("native nova_ui_test_stale_texture failed")
        stale_texture = {
            "oldHandle": stale.oldHandle,
            "newHandle": stale.newHandle,
            "reusedSameSlot": stale.reusedSameSlot,
            "staleRejected": stale.staleRejected,
            "newAccepted": stale.newAccepted,
            "newTextureDrawHits": stale.newTextureDrawHits,
            "staleRejectionCountAfter": stale.staleRejectionCountAfter,
        }

        if api.nova_reset() != 0:
            raise RuntimeError("native nova_reset failed")
        hud_before = read_hud()
        btn = boxes["btn_add_score"]
        miss_left = click_at(btn["x"] - 1, btn["y"] + btn["height"] // 2)
        miss_right = click_at(btn["x"] + btn["width"] + 1, btn["y"] + btn["height"] // 2)
        miss_bottom = click_at(btn["x"] + btn["width"] // 2, btn["y"] + btn["height"] + 1)
        state_after_miss = read_state()
        hud_after_miss = read_hud()

        hit_center = click_at(btn["x"] + btn["width"] // 2, btn["y"] + btn["height"] // 2)
        state_after_hit = read_state()
        hud_after_hit = read_hud()

        replay_trace = {}
        for name, counts in sessions.items():
            if api.nova_reset() != 0:
                raise RuntimeError(f"native nova_reset failed for {name}")
            steps = []
            for idx, clicks in enumerate(counts, 1):
                rc = api.nova_step(idx, clicks)
                snap = [api.nova_read(f) for f in range(6)]
                st = read_state()
                steps.append(
                    {
                        "tick": idx,
                        "clicks": clicks,
                        "rc": rc,
                        "snapshot": snap,
                        "hudText": read_hud(),
                        "lastClickRelayoutDelta": st.lastClickRelayoutDelta if clicks > 0 else 0,
                        "drawCommandsLastFrame": st.drawCommandsLastFrame,
                    }
                )
            replay_trace[name] = steps

        render_stats_final = get_render()

        return {
            "target": "win-x64",
            "boxes": boxes,
            "textMeasurements": text_measurements,
            "missingGlyphRecovery": missing_glyph_recovery,
            "fontStats": font_stats,
            "renderStatsInitial": render_stats_initial,
            "renderStatsFinal": render_stats_final,
            "staleTexture": stale_texture,
            "interaction": {
                "hudBefore": hud_before,
                "missLeft": miss_left,
                "missRight": miss_right,
                "missBottom": miss_bottom,
                "scoreAfterMiss": state_after_miss.score,
                "xAfterMiss": state_after_miss.x,
                "hudAfterMiss": hud_after_miss,
                "hitCenter": hit_center,
                "scoreAfterHit": state_after_hit.score,
                "xAfterHit": state_after_hit.x,
                "hudAfterHit": hud_after_hit,
            },
            "replayTrace": replay_trace,
        }
    finally:
        api.nova_ui_shutdown()


def assert_probe_results(result: dict, sessions: dict) -> None:
    target = result["target"]

    # RML-02 assertions
    expected_widths = {
        "加分": 40,               # 20 + 20
        "得分 10": 70,            # 20 + 20 + 10 + 10 + 10
        "Score 10": 82,           # 12 + 10 + 10 + 10 + 10 + 10 + 10 + 10
        "得分 10 / Score 10": 182, # 70 + 10 + 10 + 10 + 82
    }
    for m in result["textMeasurements"]:
        if m["utf8Errors"] != 0 or m["pixelAligned"] != 1 or m["missingCount"] != 0:
            raise AssertionError(f"{target}: bad text metrics for {m['text']}: {m}")
        if m["widthPx"] != expected_widths[m["text"]]:
            raise AssertionError(
                f"{target}: width mismatch for {m['text']}: expected {expected_widths[m['text']]}, got {m['widthPx']}"
            )

    rec = result["missingGlyphRecovery"]
    if not (
        rec["codepoint"] == 0x5206
        and rec["missingBefore"] > 0
        and rec["placeholderBefore"] > 0
        and rec["versionAfter"] > rec["versionBefore"]
        and rec["refilledAfter"] > 0
        and rec["widthBeforePx"] == 50
        and rec["widthAfterPx"] == 60
        and rec["geometryRegenerated"] == 1
    ):
        raise AssertionError(f"{target}: missing glyph recovery failed: {rec}")

    fs = result["fontStats"]
    if fs["atlasPaddingPx"] != 1 or fs["utf8DecodeErrors"] != 0 or fs["glyphsRasterized"] <= 0:
        raise AssertionError(f"{target}: bad font stats: {fs}")

    # RML-03 assertions
    rs = result["renderStatsInitial"]
    if rs["compiledGeometries"] <= 0 or rs["drawCommandsLastFrame"] <= 0 or rs["invalidIndexRejections"] != 0:
        raise AssertionError(f"{target}: bad render stats: {rs}")
    if rs["scissorEnableCalls"] <= 0 or rs["scissorSetCalls"] <= 0:
        raise AssertionError(f"{target}: scissor was not exercised by clip_box: {rs}")
    if rs["lastScissorRect"]["width"] <= 0 or rs["lastScissorRect"]["height"] <= 0:
        raise AssertionError(f"{target}: invalid scissor rect: {rs['lastScissorRect']}")

    btn = result["boxes"]["btn_add_score"]
    # CSS content-box: width 160 + 2*20 padding = 200, height 48 + 2*10 padding = 68.
    if btn["width"] != 200 or btn["height"] != 68:
        raise AssertionError(f"{target}: unexpected button box: {btn}")

    st = result["staleTexture"]
    if not (
        st["reusedSameSlot"] == 1
        and st["staleRejected"] == 1
        and st["newAccepted"] == 1
        and st["newTextureDrawHits"] == 1
        and st["staleRejectionCountAfter"] >= 1
    ):
        raise AssertionError(f"{target}: stale texture generational check failed: {st}")

    # RML-04 assertions
    inter = result["interaction"]
    if inter["hudBefore"] != "得分 0":
        raise AssertionError(f"{target}: unexpected initial HUD text: {inter['hudBefore']!r}")
    for key in ("missLeft", "missRight", "missBottom"):
        if inter[key]["scoreEventDelta"] != 0:
            raise AssertionError(f"{target}: outside-edge click {key} triggered score event: {inter[key]}")
    if inter["scoreAfterMiss"] != 0 or inter["xAfterMiss"] != 360 or inter["hudAfterMiss"] != "得分 0":
        raise AssertionError(f"{target}: state changed on miss clicks: {inter}")
    if (
        inter["hitCenter"]["scoreEventDelta"] != 1
        or inter["hitCenter"]["relayoutDelta"] != 1
        or inter["scoreAfterHit"] != 10
        or inter["xAfterHit"] != 376
        or inter["hudAfterHit"] != "得分 10"
    ):
        raise AssertionError(f"{target}: inside-button click assertion failed: {inter}")

    # Full replay oracle check matching TASK-001-00 input.json
    for name, counts in sessions.items():
        steps = result["replayTrace"][name]
        if len(steps) != len(counts):
            raise AssertionError(f"{target}/{name}: step count mismatch")
        seq = 0
        for tick_idx, (clicks, step) in enumerate(zip(counts, steps), 1):
            seq += clicks
            expected_snap = [tick_idx, 10 * seq, 360 + 16 * seq, 640, seq, clicks]
            if step["rc"] != 0 or step["snapshot"] != expected_snap:
                raise AssertionError(f"{target}/{name} tick {tick_idx}: expected {expected_snap}, got {step}")
            expected_hud = f"得分 {10 * seq}"
            if step["hudText"] != expected_hud:
                raise AssertionError(f"{target}/{name} tick {tick_idx}: expected HUD {expected_hud!r}, got {step['hudText']!r}")
            if clicks > 0 and step["lastClickRelayoutDelta"] != 1:
                raise AssertionError(f"{target}/{name} tick {tick_idx}: expected relayoutDelta=1, got {step['lastClickRelayoutDelta']}")


def compare_dual_targets(native_res: dict, wasm_res: dict) -> None:
    keys = (
        "boxes",
        "textMeasurements",
        "missingGlyphRecovery",
        "fontStats",
        "renderStatsInitial",
        "renderStatsFinal",
        "staleTexture",
        "interaction",
        "replayTrace",
    )
    for key in keys:
        if native_res[key] != wasm_res[key]:
            raise AssertionError(f"Cross-target mismatch in {key}:\nNATIVE={native_res[key]}\nWASM={wasm_res[key]}")


def run(output_dir: Path, baseline_dir: Path, expected_manifest_sha: str, rmlui_dir: Path) -> dict:
    source_hashes = {name: sha256_file(ROOT / name) for name in SOURCES}
    manifest_sha, dep_info, sessions = replay.consume(baseline_dir, "RmlUi")
    if manifest_sha != expected_manifest_sha:
        raise ValueError(
            f"baseline manifest mismatch: expected {expected_manifest_sha}, got {manifest_sha}"
        )
    lock = replay.read(baseline_dir / "baseline.lock.json")
    rmlui_meta = verify_locked_rmlui_checkout(rmlui_dir, dep_info["commit"])

    tools = {}
    for name in ("cmake", "ninja", "g++", "em++", "node", "objdump", "nm"):
        tools[name] = execute(output_dir, name, "--version").stdout.splitlines()[0]

    header_check = verify_public_header_standalone(output_dir)

    native_dir = build_target(output_dir, "native", rmlui_dir)
    wasm_dir = build_target(output_dir, "wasm", rmlui_dir)

    rml01_audit = run_rml01_audits(output_dir, native_dir, wasm_dir, rmlui_dir)

    rml_text = (ROOT / "hud.rml").read_text(encoding="utf-8")
    rcss_text = (ROOT / "hud.rcss").read_text(encoding="utf-8")

    native_res = run_native_probe(native_dir / "nova_ui_probe.dll", rml_text, rcss_text, sessions)
    save_json(native_dir / "results.json", native_res)
    assert_probe_results(native_res, sessions)

    wasm_payload = json.dumps(
        {
            "jsPath": str(wasm_dir / "nova_ui_probe.js"),
            "wasmPath": str(wasm_dir / "nova_ui_probe.wasm"),
            "rml": rml_text,
            "rcss": rcss_text,
            "textSamples": TEXT_SAMPLES,
            "sessions": sessions,
            "brotli": lock["brotli"],
        },
        ensure_ascii=False,
    )
    wasm_proc = execute(output_dir, "node", ROOT / "wasm_driver.cjs", payload=wasm_payload)
    wasm_res = json.loads(wasm_proc.stdout)
    save_json(wasm_dir / "results.json", wasm_res)
    assert_probe_results(wasm_res, sessions)

    compare_dual_targets(native_res, wasm_res)

    packaging = compute_packaging_deltas(baseline_dir, expected_manifest_sha, wasm_res["sizes"])

    # RML-05 negative check: mismatched baseline fingerprint MUST be refused.
    bad_fingerprint_rejected = False
    try:
        compute_packaging_deltas(baseline_dir, "0" * 64, wasm_res["sizes"])
    except ValueError:
        bad_fingerprint_rejected = True
    if not bad_fingerprint_rejected:
        raise RuntimeError("RML-05 negative check failed: mismatched baseline fingerprint was accepted")
    packaging["negativeMismatchedBaselineRejected"] = True

    tools["brotli"] = wasm_res["brotliVersion"]

    artifacts = [
        native_dir / "nova_ui_probe.dll",
        native_dir / "nova_ui_probe.map",
        native_dir / "results.json",
        native_dir / "CMakeCache.txt",
        native_dir / "compile_commands.json",
        wasm_dir / "nova_ui_probe.wasm",
        wasm_dir / "nova_ui_probe.wasm.br",
        wasm_dir / "nova_ui_probe.js",
        wasm_dir / "nova_ui_probe.js.br",
        wasm_dir / "nova_ui_probe.map",
        wasm_dir / "results.json",
        wasm_dir / "CMakeCache.txt",
        wasm_dir / "compile_commands.json",
    ]

    summary = {
        "schema": 1,
        "task": "TASK-001-02",
        "test": "TEST-001-02",
        "host": platform.platform(),
        "python": platform.python_version(),
        "tools": tools,
        "sources": source_hashes,
        "rmluiCheckout": rmlui_meta,
        "standalonePublicHeaderCheck": header_check,
        "rml01Audit": rml01_audit,
        "packaging": packaging,
        "crossTargetParity": True,
        "sessionsReplayed": len(sessions),
        "ticksReplayed": sum(len(v) for v in sessions.values()),
        "artifacts": {
            p.relative_to(output_dir).as_posix(): {"bytes": p.stat().st_size, "sha256": sha256_file(p)}
            for p in artifacts
        },
    }
    save_json(output_dir / "manifest.json", summary)

    print(
        f"PASS TEST-001-02 (RML-01..05): win-x64 & wasm32 parity OK, "
        f"{summary['sessionsReplayed']} runs / {summary['ticksReplayed']} ticks, "
        f"wasm={packaging['rmluiProbe']['wasmRawBytes']} B raw / {packaging['rmluiProbe']['wasmBrotliBytes']} B br, "
        f"js={packaging['rmluiProbe']['jsRawBytes']} B raw / {packaging['rmluiProbe']['jsBrotliBytes']} B br, "
        f"delta_wasm=+{packaging['delta']['wasmRawDeltaBytes']} B raw / +{packaging['delta']['wasmBrotliDeltaBytes']} B br"
    )
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, help="Fresh out-of-source output directory")
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE_DIR)
    parser.add_argument("--baseline-sha256", default=DEFAULT_BASELINE_MANIFEST_SHA256)
    parser.add_argument("--rmlui", type=Path, default=DEFAULT_RMLUI_DIR)
    args = parser.parse_args()

    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    out = (args.output or Path(tempfile.gettempdir()) / "NovaEngine/TASK-001-02" / stamp).resolve()
    if out.is_relative_to(REPO_ROOT):
        sys.exit("Refusing to write build artifacts inside the repository; pass an out-of-source --output path")
    out.mkdir(parents=True, exist_ok=False)
    print(f"Evidence output: {out}", flush=True)
    run(out, args.baseline, args.baseline_sha256, args.rmlui)
