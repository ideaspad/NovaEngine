"""Reproducible build, link-audit, dual-target verification, and packaging cost driver for TASK-001-02 (RML-01..05)."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import ctypes
import datetime
import hashlib
import json
import math
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
REPO_ROOT = ROOT.parents[1]
_COMMON_DIR = str(REPO_ROOT / "probes" / "common")
if _COMMON_DIR not in sys.path:
    sys.path.append(_COMMON_DIR)
import replay  # noqa: E402

DEFAULT_BASELINE_DIR = Path("C:/AA/.temp/NovaEngine/TASK-001-00/review-20261215/first")
DEFAULT_BASELINE_MANIFEST_SHA256 = "42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa"
DEFAULT_RMLUI_DIR = Path("C:/AA/.temp/NovaEngine/deps/rmlui-58c75153")

DEFAULT_SUBPROCESS_TIMEOUT = 600
GIT_TIMEOUT = 60
VERSION_TIMEOUT = 60

_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_GIT_COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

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

PUBLIC_HEADERS = (
    "nova_ui_probe.h",
    "rml_font_bridge.hpp",
    "rml_render_bridge.hpp",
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


def _is_strict_int(value) -> bool:
    return type(value) is int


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
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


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
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")


def validate_output_dir(raw_output, forbidden_roots=(REPO_ROOT,)) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\", "//", "\\/", "/\\")):
        raise ValueError(f"--output must not use UNC or device path prefix: {raw_output}")
    raw_path = Path(text)
    if raw_path.drive.startswith(("\\\\", "//")):
        raise ValueError(f"--output must not use UNC or device drive: {raw_output}")
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
            raise ValueError(f"--output path or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized)
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = []
    for root in forbidden_roots:
        r = Path(root)
        roots.append(Path(os.path.abspath(r)))
        roots.append(r.resolve(strict=False))
        if r.parent != r and (r.parent / ".git").exists():
            roots.append(Path(os.path.abspath(r.parent)))
            roots.append(r.parent.resolve(strict=False))

    for forbidden in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(forbidden):
                raise ValueError(f"--output must be outside {forbidden}: {candidate}")
            if forbidden.is_relative_to(candidate):
                raise ValueError(f"--output must not be an ancestor of {forbidden}: {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in result:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw):
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent=2, ensure_ascii=False) -> str:
    return json.dumps(obj, indent=indent, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(command) -> list[str]:
    if isinstance(command, (str, bytes, bytearray)) or not isinstance(command, (list, tuple)) or not command:
        raise ValueError("subprocess command must be a non-empty sequence of arguments")
    args = []
    for idx, item in enumerate(command):
        if item is None:
            raise ValueError(f"subprocess command argument at index {idx} is None")
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else str(item)
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess argument at index {idx}: {item!r}")
        if idx == 0:
            if not text.strip():
                raise ValueError("subprocess executable must be non-empty")
            resolved = shutil.which(text)
            if resolved:
                text = resolved
        args.append(text)
    if os.name == "nt" and args[0].lower().endswith((".bat", ".cmd")):
        args = ["cmd", "/c", *args]
    return args


def _child_env(extra=None) -> dict[str, str]:
    env = dict(os.environ)
    if extra:
        env.update(extra)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_json(path: Path, data: object) -> None:
    encoded = strict_json_dumps(data, indent=2, ensure_ascii=False) + "\n"
    path.write_text(encoded, encoding="utf-8")


def execute(directory: Path, *args, payload=None, allow_fail=False, timeout=DEFAULT_SUBPROCESS_TIMEOUT):
    timeout_s = _validate_timeout(timeout)
    cmd = _validate_cmd(list(args))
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
            timeout=timeout_s,
            shell=False,
            env=_child_env(),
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
    if not isinstance(cache_text, str) or "\x00" in cache_text:
        return ["CMakeCache input must be a valid string without NUL bytes"]
    violations = []
    entries = {}
    for line in cache_text.splitlines():
        if not line or line.startswith(("#", "//")):
            continue
        if "=" in line:
            key, val = line.split("=", 1)
            k = key.strip()
            v = val.strip()
            if k in entries and entries[k] != v:
                violations.append(f"CMakeCache duplicate conflicting key {k}: {entries[k]!r} vs {v!r}")
            entries[k] = v
    for key, expected in REQUIRED_CMAKE_CACHE_ENTRIES.items():
        actual = entries.get(key)
        if actual != expected:
            violations.append(f"CMakeCache mismatch for {key}: expected {expected!r}, got {actual!r}")
    return violations


def audit_link_and_symbols(text: str, label: str) -> list[str]:
    """Return list of RML-01 forbidden dependency hits in a link map or symbol dump."""
    if not isinstance(text, str) or "\x00" in text or not text.strip():
        return [f"{label}: empty or invalid audit input"]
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
    if not isinstance(expected_manifest_sha256, str) or not _SHA256_RE.fullmatch(expected_manifest_sha256):
        raise ValueError(f"invalid expected_manifest_sha256: {expected_manifest_sha256!r}")
    if not isinstance(wasm_sizes, dict):
        raise ValueError("wasm_sizes must be a dict")
    required_size_keys = (
        "wasmRawBytes",
        "wasmBrotliBytes",
        "jsRawBytes",
        "jsBrotliBytes",
        "combinedRawBytes",
        "combinedBrotliBytes",
    )
    for key in required_size_keys:
        val = wasm_sizes.get(key)
        if not _is_strict_int(val) or val < 0:
            raise ValueError(f"invalid wasm_sizes[{key!r}]: {val!r}")
    if wasm_sizes["combinedRawBytes"] != wasm_sizes["wasmRawBytes"] + wasm_sizes["jsRawBytes"]:
        raise ValueError("wasm_sizes combinedRawBytes does not equal wasmRawBytes + jsRawBytes")
    if wasm_sizes["combinedBrotliBytes"] != wasm_sizes["wasmBrotliBytes"] + wasm_sizes["jsBrotliBytes"]:
        raise ValueError("wasm_sizes combinedBrotliBytes does not equal wasmBrotliBytes + jsBrotliBytes")

    manifest_sha, dep_info, _sessions = replay.consume(baseline_dir, "RmlUi")
    if manifest_sha != expected_manifest_sha256:
        raise ValueError(
            f"baseline manifest fingerprint mismatch: expected {expected_manifest_sha256}, got {manifest_sha}"
        )
    manifest = replay.read(baseline_dir / "manifest.json")
    base_wasm_raw = manifest["artifacts"]["wasm/nova_m0.wasm"]["bytes"]
    base_wasm_br = manifest["artifacts"]["wasm/nova_m0.wasm.br"]["bytes"]
    if not _is_strict_int(base_wasm_raw) or base_wasm_raw < 0:
        raise ValueError(f"invalid baseline wasmRawBytes: {base_wasm_raw!r}")
    if not _is_strict_int(base_wasm_br) or base_wasm_br < 0:
        raise ValueError(f"invalid baseline wasmBrotliBytes: {base_wasm_br!r}")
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


def verify_locked_rmlui_checkout(rmlui_dir: Path, expected_commit: str, timeout=GIT_TIMEOUT) -> dict:
    if not isinstance(expected_commit, str) or not _GIT_COMMIT_RE.fullmatch(expected_commit):
        raise ValueError(f"invalid expected RmlUi commit: {expected_commit!r}")
    timeout_s = _validate_timeout(timeout)
    rmlui_path = Path(rmlui_dir)
    if not rmlui_path.is_dir():
        raise ValueError(f"RmlUi directory does not exist: {rmlui_path}")

    head_cmd = _validate_cmd(["git", "-C", str(rmlui_path), "rev-parse", "HEAD"])
    head_proc = subprocess.run(
        head_cmd,
        text=True,
        encoding="utf-8",
        errors="replace",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout_s,
        shell=False,
        env=_child_env(),
    )
    if head_proc.returncode != 0:
        raise RuntimeError(f"git rev-parse failed for {rmlui_path}: {head_proc.stderr.strip()}")
    head = head_proc.stdout.strip()

    status_cmd = _validate_cmd(["git", "-C", str(rmlui_path), "status", "--short"])
    status_proc = subprocess.run(
        status_cmd,
        text=True,
        encoding="utf-8",
        errors="replace",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout_s,
        shell=False,
        env=_child_env(),
    )
    if status_proc.returncode != 0:
        raise RuntimeError(f"git status failed for {rmlui_path}: {status_proc.stderr.strip()}")
    status = status_proc.stdout.strip()

    if head != expected_commit:
        raise ValueError(f"RmlUi commit mismatch: expected {expected_commit}, got {head}")
    if status:
        raise ValueError(f"RmlUi checkout has local modifications:\n{status}")
    return {"path": str(rmlui_path), "commit": head, "dirty": False}


def verify_public_header_standalone(directory: Path) -> dict:
    """ADR-0012: Verify all public headers compile standalone WITHOUT RmlUi include path and WITHOUT STL."""
    probe_cc = directory / "standalone_header_check.cpp"
    includes = "\n".join(f'#include "{hdr}"' for hdr in PUBLIC_HEADERS)
    probe_cc.write_text(
        f"{includes}\n"
        "int main() { NovaUiState s = {}; nova::ui_probe::NovaVertex2D v = {}; "
        "return s.tick + static_cast<int>(v.a); }\n",
        encoding="utf-8",
    )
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
            timeout=DEFAULT_SUBPROCESS_TIMEOUT,
        )
        results[label] = {
            "returncode": proc.returncode,
            "noRmlUiIncludePath": True,
            "noStdIncXX": True,
            "headersChecked": list(PUBLIC_HEADERS),
        }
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
    execute(directory, *configure, timeout=DEFAULT_SUBPROCESS_TIMEOUT)
    execute(directory, "cmake", "--build", build_dir, "-j", "8", timeout=DEFAULT_SUBPROCESS_TIMEOUT)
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
            imports = execute(directory, "objdump", "-p", dll, timeout=DEFAULT_SUBPROCESS_TIMEOUT).stdout
            lib_syms = execute(directory, "nm", "--defined-only", lib, timeout=DEFAULT_SUBPROCESS_TIMEOUT).stdout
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
                lib_syms = execute(directory, emnm, "--defined-only", lib, timeout=DEFAULT_SUBPROCESS_TIMEOUT).stdout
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
        timeout=DEFAULT_SUBPROCESS_TIMEOUT,
    )
    neg_cache_text = (
        (neg_dir / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
        if (neg_dir / "CMakeCache.txt").exists()
        else ""
    )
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
    synth_syms = audit_link_and_symbols(
        "0x1000 FT_Init_FreeType\n0x2000 lunasvg::Document\n0x3000 rlottie::Animation\n",
        "synthetic",
    )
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
    api.nova_ui_set_glyph_blocked.argtypes = [ctypes.c_uint32, ctypes.c_int32]
    api.nova_ui_set_glyph_blocked.restype = ctypes.c_int32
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
    if not isinstance(result, dict):
        raise AssertionError("probe result must be a dict")
    target = result["target"]

    # RML-02 assertions
    expected_widths = {
        "加分": 40,                # 20 + 20
        "得分 10": 70,             # 20 + 20 + 10 + 10 + 10
        "Score 10": 82,            # 12 + 10 + 10 + 10 + 10 + 10 + 10 + 10
        "得分 10 / Score 10": 182,  # 70 + 10 + 10 + 10 + 82
    }
    measurements = result["textMeasurements"]
    if not isinstance(measurements, list) or len(measurements) != len(expected_widths):
        raise AssertionError(f"{target}: expected {len(expected_widths)} textMeasurements, got {len(measurements)}")
    seen_texts = set()
    for m in measurements:
        text = m["text"]
        if text not in expected_widths or text in seen_texts:
            raise AssertionError(f"{target}: unexpected or duplicate text sample {text!r}")
        seen_texts.add(text)
        for field in ("widthPx", "utf8Errors", "pixelAligned", "missingCount"):
            if not _is_strict_int(m[field]):
                raise AssertionError(f"{target}: non-int text metric {field}={m[field]!r} for {text}")
        if m["utf8Errors"] != 0 or m["pixelAligned"] != 1 or m["missingCount"] != 0:
            raise AssertionError(f"{target}: bad text metrics for {text}: {m}")
        if m["widthPx"] != expected_widths[text]:
            raise AssertionError(
                f"{target}: width mismatch for {text}: expected {expected_widths[text]}, got {m['widthPx']}"
            )

    rec = result["missingGlyphRecovery"]
    for field in (
        "codepoint",
        "missingBefore",
        "placeholderBefore",
        "versionBefore",
        "versionAfter",
        "refilledAfter",
        "widthBeforePx",
        "widthAfterPx",
        "geometryRegenerated",
    ):
        if not _is_strict_int(rec[field]):
            raise AssertionError(f"{target}: non-int recovery field {field}={rec[field]!r}")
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
    for field in ("atlasPaddingPx", "utf8DecodeErrors", "glyphsRasterized"):
        if not _is_strict_int(fs[field]):
            raise AssertionError(f"{target}: non-int font stat {field}={fs[field]!r}")
    if fs["atlasPaddingPx"] != 1 or fs["utf8DecodeErrors"] != 0 or fs["glyphsRasterized"] <= 0:
        raise AssertionError(f"{target}: bad font stats: {fs}")

    # RML-03 assertions
    rs = result["renderStatsInitial"]
    for field in (
        "compiledGeometries",
        "drawCommandsLastFrame",
        "invalidIndexRejections",
        "scissorEnableCalls",
        "scissorSetCalls",
    ):
        if not _is_strict_int(rs[field]):
            raise AssertionError(f"{target}: non-int render stat {field}={rs[field]!r}")
    if rs["compiledGeometries"] <= 0 or rs["drawCommandsLastFrame"] <= 0 or rs["invalidIndexRejections"] != 0:
        raise AssertionError(f"{target}: bad render stats: {rs}")
    if rs["scissorEnableCalls"] <= 0 or rs["scissorSetCalls"] <= 0:
        raise AssertionError(f"{target}: scissor was not exercised by clip_box: {rs}")
    scissor = rs["lastScissorRect"]
    if (
        not _is_strict_int(scissor["width"])
        or not _is_strict_int(scissor["height"])
        or scissor["width"] <= 0
        or scissor["height"] <= 0
    ):
        raise AssertionError(f"{target}: invalid scissor rect: {scissor}")

    btn = result["boxes"]["btn_add_score"]
    # CSS content-box: width 160 + 2*20 padding = 200, height 48 + 2*10 padding = 68.
    if (
        not _is_strict_int(btn["width"])
        or not _is_strict_int(btn["height"])
        or btn["width"] != 200
        or btn["height"] != 68
    ):
        raise AssertionError(f"{target}: unexpected button box: {btn}")

    st = result["staleTexture"]
    for field in (
        "reusedSameSlot",
        "staleRejected",
        "newAccepted",
        "newTextureDrawHits",
        "staleRejectionCountAfter",
    ):
        if not _is_strict_int(st[field]):
            raise AssertionError(f"{target}: non-int stale texture field {field}={st[field]!r}")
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
        delta = inter[key]["scoreEventDelta"]
        if not _is_strict_int(delta) or delta != 0:
            raise AssertionError(f"{target}: outside-edge click {key} triggered score event: {inter[key]}")
    if (
        not _is_strict_int(inter["scoreAfterMiss"])
        or not _is_strict_int(inter["xAfterMiss"])
        or inter["scoreAfterMiss"] != 0
        or inter["xAfterMiss"] != 360
        or inter["hudAfterMiss"] != "得分 0"
    ):
        raise AssertionError(f"{target}: state changed on miss clicks: {inter}")
    if (
        not _is_strict_int(inter["hitCenter"]["scoreEventDelta"])
        or not _is_strict_int(inter["hitCenter"]["relayoutDelta"])
        or not _is_strict_int(inter["scoreAfterHit"])
        or not _is_strict_int(inter["xAfterHit"])
        or inter["hitCenter"]["scoreEventDelta"] != 1
        or inter["hitCenter"]["relayoutDelta"] != 1
        or inter["scoreAfterHit"] != 10
        or inter["xAfterHit"] != 376
        or inter["hudAfterHit"] != "得分 10"
    ):
        raise AssertionError(f"{target}: inside-button click assertion failed: {inter}")

    # Full replay oracle check matching TASK-001-00 input.json
    trace = result["replayTrace"]
    if not isinstance(trace, dict) or set(trace.keys()) != set(sessions.keys()):
        raise AssertionError(
            f"{target}: replayTrace session keys mismatch: expected {sorted(sessions)}, got {sorted(trace)}"
        )
    for name, counts in sessions.items():
        steps = trace[name]
        if len(steps) != len(counts):
            raise AssertionError(f"{target}/{name}: step count mismatch")
        seq = 0
        for tick_idx, (clicks, step) in enumerate(zip(counts, steps), 1):
            seq += clicks
            expected_snap = [tick_idx, 10 * seq, 360 + 16 * seq, 640, seq, clicks]
            if (
                not _is_strict_int(step["rc"])
                or step["rc"] != 0
                or not all(_is_strict_int(v) for v in step["snapshot"])
                or step["snapshot"] != expected_snap
            ):
                raise AssertionError(f"{target}/{name} tick {tick_idx}: expected {expected_snap}, got {step}")
            expected_hud = f"得分 {10 * seq}"
            if step["hudText"] != expected_hud:
                raise AssertionError(
                    f"{target}/{name} tick {tick_idx}: expected HUD {expected_hud!r}, got {step['hudText']!r}"
                )
            if clicks > 0 and (
                not _is_strict_int(step["lastClickRelayoutDelta"]) or step["lastClickRelayoutDelta"] != 1
            ):
                raise AssertionError(
                    f"{target}/{name} tick {tick_idx}: expected relayoutDelta=1, got {step['lastClickRelayoutDelta']}"
                )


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
    output_dir = validate_output_dir(output_dir, forbidden_roots=(REPO_ROOT,))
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
        tools[name] = execute(output_dir, name, "--version", timeout=VERSION_TIMEOUT).stdout.splitlines()[0]

    header_check = verify_public_header_standalone(output_dir)

    native_dir = build_target(output_dir, "native", rmlui_dir)
    wasm_dir = build_target(output_dir, "wasm", rmlui_dir)

    rml01_audit = run_rml01_audits(output_dir, native_dir, wasm_dir, rmlui_dir)

    rml_text = (ROOT / "hud.rml").read_text(encoding="utf-8")
    rcss_text = (ROOT / "hud.rcss").read_text(encoding="utf-8")

    native_res = run_native_probe(native_dir / "nova_ui_probe.dll", rml_text, rcss_text, sessions)
    save_json(native_dir / "results.json", native_res)
    assert_probe_results(native_res, sessions)

    wasm_payload = strict_json_dumps(
        {
            "jsPath": str(wasm_dir / "nova_ui_probe.js"),
            "wasmPath": str(wasm_dir / "nova_ui_probe.wasm"),
            "rml": rml_text,
            "rcss": rcss_text,
            "textSamples": TEXT_SAMPLES,
            "sessions": sessions,
            "brotli": lock["brotli"],
        },
        indent=None,
        ensure_ascii=False,
    )
    wasm_proc = execute(
        output_dir,
        "node",
        ROOT / "wasm_driver.cjs",
        payload=wasm_payload,
        timeout=DEFAULT_SUBPROCESS_TIMEOUT,
    )
    wasm_res = strict_json_loads(wasm_proc.stdout)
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
    raw_out = args.output or (Path(tempfile.gettempdir()) / "NovaEngine/TASK-001-02" / stamp)
    try:
        out = validate_output_dir(raw_out, forbidden_roots=(REPO_ROOT,))
    except ValueError as exc:
        sys.exit(f"Refusing unsafe --output path: {exc}")
    out.mkdir(parents=True, exist_ok=False)
    print(f"Evidence output: {out}", flush=True)
    run(out, args.baseline, args.baseline_sha256, args.rmlui)
