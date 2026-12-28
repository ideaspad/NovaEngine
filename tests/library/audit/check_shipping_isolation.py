"""Pure-Python 3.11+ cross-platform shipping isolation auditor (SPEC-010 LBAUDIT-01).

Scans shipping artifacts across all four NovaEngine Library platforms without
requiring external toolchains (dumpbin, llvm-nm, llvm-readelf, otool, etc.):

  - Windows PE (.exe) or Windows shipping deployment directory
  - Web shipping deployment directory (.wasm / .js / .html / .json)
  - Android shipping APK (.apk, including embedded AArch64/ELF .so and assets)
  - iOS shipping IPA (.ipa, including Info.plist and embedded Mach-O binaries)

Detects forbidden development artifacts:
  - Development inspection & control surfaces (novaInspect, NovaWebObserve,
    NovaLocalBridge, novaReceive/novaReply, etc.)
  - Trace symbols & libraries (NovaTrace, Nova::Trace / nova::trace, MSVC
    @trace@nova@@, Itanium _ZN4nova5trace / _ZN4Nova5Trace, libnova_trace.*,
    DrawObserved, NOVA_GRAPHICS_TRACE)
  - Development source maps (sources.json, delivery.json sourceMap/development
    profile, .js.map / .wasm.map / .debug.wasm, sourceMappingURL)
  - Private / dev-only headers (*_internal.hpp, *_private.hpp, texture_port.hpp,
    frame_queues.hpp, rhi.hpp, graphics_trace.hpp, graphics_test.hpp,
    trace_session.hpp, nova/trace.hpp, world_update*.hpp, engine internal src
    paths, or any C/C++ headers shipped in a bundle)
  - Local workspace & developer machine paths (F:/NovaEngine, C:/Users/,
    Windows drive-letter paths, POSIX /Users/<name>/ and /home/<name>/,
    CodeView PDB paths, Mach-O LC_RPATH)

Pure Python standard library only. Never executes audited binaries.
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import gzip
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import plistlib
import re
import stat
import struct
import sys
from typing import Iterable
import zipfile

SCHEMA = "nova.library.shipping_isolation.v1"
RUNTIME_PROVENANCE_SCHEMA = "nova.library.runtime_provenance.v1"
_VALID_TARGETS = ("windows", "web", "android", "ios")

# Hard caps to protect offline auditing against malformed/hostile archives.
MAX_GZIP_BYTES = 128 * 1024 * 1024
MAX_ZIP_ENTRY_BYTES = 256 * 1024 * 1024
MAX_PE_TABLE_ENTRIES = 65536
MAX_ELF_SYMBOLS = 200_000
MAX_MACHO_SYMBOLS = 200_000

# ---------------------------------------------------------------------------
# Data types & exceptions
# ---------------------------------------------------------------------------


class AuditInputError(ValueError):
    """Raised when an input artifact is missing, unreadable, or structurally corrupt."""


@dataclass(frozen=True)
class Finding:
    ruleId: str
    category: str
    location: str
    match: str
    detail: str
    encoding: str = "utf-8"

    def to_dict(self) -> dict[str, str]:
        return asdict(self)


@dataclass(frozen=True)
class RuntimeProvenanceFile:
    sha256: str
    allowed_rule_ids: tuple[str, ...]
    allowed_prefixes: tuple[str, ...]
    authenticode_subject: str | None = None


@dataclass(frozen=True)
class RuntimeProvenanceManifest:
    schema: str
    manifest_sha256: str
    target: str
    runtime_name: str
    runtime_version: str
    vendor: str
    files: dict[str, RuntimeProvenanceFile]


# ---------------------------------------------------------------------------
# Forbidden artifact rule definitions
# ---------------------------------------------------------------------------

# 1. Development inspection / control surface markers
# Use (?<![A-Za-z0-9]) instead of \b so Mach-O leading '_' and Emscripten
# '__em_js__' prefixes (e.g. __em_js__NovaLocalBridge, _NovaWebObserve) match.
_DEV_INSPECT_RE = re.compile(
    r"(?<![A-Za-z0-9])(?:"
    r"novaInspect|"
    r"NovaWebObserve|"
    r"NovaWebEndObservation|"
    r"novaWebView|"
    r"NovaLocalBridge|"
    r"NovaReceive|"
    r"NovaReply|"
    r"novaReceive|"
    r"novaReply|"
    r"NovaPollRestore|"
    r"NovaRemoveListeners|"
    r"NovaRequestLoss|"
    r"GetOrCreateWithForcedKeyForTest"
    r")(?![A-Za-z0-9])"
)

# 2. NovaTrace / Nova::Trace / trace library & symbol markers
_NOVA_TRACE_RE = re.compile(
    r"(?:"
    r"(?<![A-Za-z0-9])NovaTrace(?:Config|_DIR|_[A-Za-z0-9_]+|[A-Za-z0-9_]*)(?![A-Za-z0-9])|"
    r"(?<![A-Za-z0-9])[Nn]ova::[Tt]race(?:::[A-Za-z0-9_~]+)?|"
    r"@trace@nova@@|"
    r"_ZN4(?:nova|Nova)5(?:trace|Trace)[A-Za-z0-9_]*|"
    r"(?<![A-Za-z0-9])(?:lib)?nova_trace\.(?:a|lib|so|dylib|dll)(?![A-Za-z0-9])|"
    r"(?<![A-Za-z0-9])nova_trace:|"
    r"(?<![A-Za-z0-9])DrawObserved(?![A-Za-z0-9])|"
    r"(?<![A-Za-z0-9])NOVA_GRAPHICS_TRACE(?![A-Za-z0-9])"
    r")"
)

# 3. Development source map references inside text/binary payloads
_SOURCES_JSON_TEXT_RE = re.compile(
    r"(?:"
    r"(?<![A-Za-z0-9_.-])sources\.json(?![A-Za-z0-9_.-])|"
    r'"sourceMap"\s*:|'
    r"//[#@]\s*sourceMappingURL\s*=|"
    r"/\*#\s*sourceMappingURL\s*="
    r")"
)

# 4. Private / dev-only header references
_EXPLICIT_PRIVATE_HEADERS = (
    "graphics_internal.hpp",
    "trace_internal.hpp",
    "world_internal.hpp",
    "webgl2_internal.hpp",
    "runtime_app_internal.hpp",
    "texture_port.hpp",
    "frame_queues.hpp",
    "rhi.hpp",
    "graphics_trace.hpp",
    "graphics_test.hpp",
    "trace_session.hpp",
    "world_update.hpp",
    "world_update_bridge.hpp",
    "coreclr_launcher.hpp",
    "spine_private_bridge.hpp",
    "spine_vendor_42_admission.hpp",
)

_PRIVATE_HEADER_RE = re.compile(
    r"(?i:"
    r"(?<![A-Za-z0-9_.-])(?:" + "|".join(re.escape(h) for h in _EXPLICIT_PRIVATE_HEADERS) + r")(?![A-Za-z0-9_.-])|"
    r"(?:^|[/\\])nova[/\\]trace\.hpp(?![A-Za-z0-9_.-])|"
    r"(?<![A-Za-z0-9_.-])[A-Za-z0-9_.-]+(?:_internal|_private)\.(?:hpp|hh|hxx|h)(?![A-Za-z0-9_.-])|"
    r"(?:^|[/\\])(?:private|internal)[/\\][A-Za-z0-9_./-]+\.(?:hpp|hh|hxx|h)(?![A-Za-z0-9_.-])|"
    r"(?:^|[/\\])engine/(?:bridges|rendering/library/src|library/src|scene/library/src|"
    r"asset/library/src|scripting/language/src|extension/spine/private)/[A-Za-z0-9_./-]+"
    r")"
)

# 5. Local workspace & developer machine paths (applied after slash normalization)
_EXPLICIT_LOCAL_PATH_RE = re.compile(
    r"(?i:"
    r"(?<![A-Za-z0-9_])f:/novaengine(?:/[A-Za-z0-9_. -]*)*|"
    r"(?<![A-Za-z0-9_])c:/users/(?:[A-Za-z0-9_. -]+(?:/[A-Za-z0-9_. -]*)*)?"
    r")"
)

_GENERIC_WIN_PATH_RE = re.compile(
    r"(?i:"
    r"(?<![A-Za-z0-9_])[a-z]:/(?!/)"
    r"(?:"
    r"(?:users|program files(?: \(x86\))?|windows|novaengine|worktrees|workspace|"
    r"projects|builds?|sdk|src|dev|temp|tmp|repos?|code|git)/[^\x00-\x1f\"'<>|*?`]{1,200}|"
    r"[A-Za-z0-9_. -]+/[A-Za-z0-9_. -]+(?:/[A-Za-z0-9_. -]+)*"
    r"\.(?:cpp|cc|cxx|c|h|hpp|hh|hxx|cs|mm|m|pdb|obj|lib|a|o|map|py|cmake|js|ts|json|sln|csproj|vcxproj)\b|"
    r"[A-Za-z0-9_. -]{2,}/[A-Za-z0-9_. -]{2,}/[A-Za-z0-9_. -]{2,}"
    r"))"
)

_POSIX_HOME_PATH_RE = re.compile(
    r"(?<![A-Za-z0-9_])/(?:Users|home)/[A-Za-z0-9._-]+/[A-Za-z0-9._/-]+"
)

# Printable string extractors for binary scanning
_ASCII_RUN_RE = re.compile(rb"[\x20-\x7e]{4,}")
_UTF16LE_RUN_RE = re.compile(rb"(?:[\x20-\x7e]\x00){4,}")

# Extensions treated as text vs binary
_WEB_TEXT_SUFFIXES = {".js", ".mjs", ".cjs", ".html", ".htm", ".json", ".css", ".svg", ".txt", ".xml"}
_HEADER_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".inl"}
_FORBIDDEN_DEV_FILENAMES = {"sources.json"}
_FORBIDDEN_DEV_SUFFIXES = (".js.map", ".wasm.map", ".debug.wasm", ".pdb", ".ilk", ".exp")

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")

_FORBIDDEN_PROVENANCE_DEBUG_NAMES = frozenset({"createdump.exe", "mscordbi.dll", "sources.json"})
_FORBIDDEN_PROVENANCE_DEBUG_SUFFIXES = (".pdb", ".map", ".dsym", ".ilk", ".exp")
_FORBIDDEN_PROVENANCE_FIRST_PARTY_NAMES = frozenset(
    {
        "novagame.exe",
        "game.dll",
        "nova.wasm",
        "nova.js",
        "novaandroid.dll",
        "novaandroid.r2r.dll",
        "libnova_android_host.so",
    }
)
_FORBIDDEN_PROVENANCE_FIRST_PARTY_PREFIXES = ("p/", "q/", "assets/p/", "assets/q/")
_FORBIDDEN_PROVENANCE_LOCAL_PREFIXES = ("f:/novaengine/", "c:/users/", "/users/", "/home/")
_HOSTED_CI_POSIX_PREFIX_RE = re.compile(
    r"^/users/runner/work/1/s/[a-z0-9._-]+/[a-z0-9._/-]+$"
)
_ANDROID_ASSEMBLY_STORE_REL = "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"
_NESTED_DLL_NAME_RE = re.compile(r"^[A-Za-z0-9_.-]+\.dll$")
_FINDING_SUBLOCATION_SUFFIXES = (
    "!pdb",
    "!export",
    "!import",
    "!import-dll",
    "!DT_NEEDED",
    "!symtab",
    "!LC_LOAD_DYLIB",
    "!LC_RPATH",
    "!LC_SYMTAB",
)
_DRIVE_ROOT_RE = re.compile(r"^[A-Za-z]:/*$")
_DRIVE_PREFIX_RE = re.compile(r"^[A-Za-z]:")


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _normalize_slashes(text: str) -> str:
    return text.replace("\\\\", "/").replace("\\/", "/").replace("\\", "/")


def _normalize_extra_prefixes(extra_paths: Iterable[str] | None) -> tuple[str, ...]:
    prefixes: list[str] = []
    for raw in extra_paths or ():
        norm = _normalize_slashes(str(raw).strip()).rstrip("/").casefold()
        if norm and norm != "/":
            prefixes.append(norm + "/")
    return tuple(dict.fromkeys(prefixes))


def _load_json_strict(raw: bytes, location: str) -> object:
    def unique_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise AuditInputError(f"duplicate JSON key {k!r} in {location}")
            obj[k] = v
        return obj

    try:
        return json.loads(raw.decode("utf-8-sig"), object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise AuditInputError(f"invalid JSON in {location}: {exc}") from exc


def _reject_symlink(path: Path) -> None:
    try:
        info = path.lstat()
    except OSError as exc:
        raise AuditInputError(f"cannot stat {path}: {exc}") from exc
    if path.is_symlink() or bool(getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise AuditInputError(f"symlink or reparse point rejected: {path}")


def _walk_directory(root: Path) -> list[tuple[str, Path]]:
    """Safely enumerate all files under root, rejecting symlinks and non-files."""
    if not root.exists():
        raise AuditInputError(f"missing directory: {root}")
    _reject_symlink(root)
    if not root.is_dir():
        raise AuditInputError(f"expected directory: {root}")
    entries: list[tuple[str, Path]] = []
    stack = [root]
    while stack:
        current = stack.pop()
        for child in sorted(current.iterdir(), key=lambda p: p.name):
            _reject_symlink(child)
            if child.is_dir():
                stack.append(child)
            elif child.is_file():
                rel = child.relative_to(root).as_posix()
                entries.append((rel, child))
            else:
                raise AuditInputError(f"non-regular file rejected: {child}")
    entries.sort(key=lambda item: item[0])
    return entries


def _validate_zip_entries(zf: zipfile.ZipFile, archive_label: str) -> list[zipfile.ZipInfo]:
    infos = zf.infolist()
    seen: set[str] = set()
    valid: list[zipfile.ZipInfo] = []
    for info in infos:
        name = info.filename
        if "\\" in name or name.startswith("/") or "\x00" in name:
            raise AuditInputError(f"unsafe archive member path {name!r} in {archive_label}")
        parts = PurePosixPath(name).parts
        if any(part == ".." for part in parts):
            raise AuditInputError(f"path traversal member {name!r} in {archive_label}")
        if name in seen:
            raise AuditInputError(f"duplicate archive member {name!r} in {archive_label}")
        seen.add(name)
        if info.file_size > MAX_ZIP_ENTRY_BYTES:
            raise AuditInputError(f"archive member {name!r} exceeds size limit ({info.file_size} bytes)")
        valid.append(info)
    return valid


def _read_cstr(data: bytes, offset: int, limit: int = 4096) -> str | None:
    if offset < 0 or offset >= len(data):
        return None
    end = data.find(b"\x00", offset, min(len(data), offset + limit))
    if end == -1:
        return None
    raw = data[offset:end]
    try:
        return raw.decode("utf-8", errors="replace")
    except Exception:
        return None


# ---------------------------------------------------------------------------
# Core text/string/symbol rule scanner
# ---------------------------------------------------------------------------


class _FindingCollector:
    def __init__(self, extra_prefixes: tuple[str, ...] = ()) -> None:
        self._extra_prefixes = extra_prefixes
        self._items: list[Finding] = []
        self._dedup: set[tuple[str, str, str]] = set()

    @property
    def findings(self) -> list[Finding]:
        return list(self._items)

    def add(
        self,
        rule_id: str,
        category: str,
        location: str,
        match: str,
        detail: str,
        encoding: str = "utf-8",
    ) -> None:
        key = (rule_id, location, match)
        if key in self._dedup:
            return
        self._dedup.add(key)
        self._items.append(
            Finding(
                ruleId=rule_id,
                category=category,
                location=location,
                match=match[:200],
                detail=detail,
                encoding=encoding,
            )
        )

    def scan_text(self, text: str, location: str, encoding: str = "utf-8", *, check_sources: bool = True) -> None:
        """Scan a decoded string (file text, symbol name, or extracted binary run)."""
        for m in _DEV_INSPECT_RE.finditer(text):
            self.add(
                "DEV_INSPECT_SYMBOL",
                "dev_inspect",
                location,
                m.group(0),
                "forbidden development inspection/control surface marker",
                encoding,
            )

        for m in _NOVA_TRACE_RE.finditer(text):
            self.add(
                "NOVA_TRACE_SYMBOL",
                "nova_trace",
                location,
                m.group(0),
                "forbidden NovaTrace / Nova::Trace symbol or library reference",
                encoding,
            )

        if check_sources:
            for m in _SOURCES_JSON_TEXT_RE.finditer(text):
                self.add(
                    "DEV_SOURCE_MAP_REF",
                    "sources_json",
                    location,
                    m.group(0),
                    "forbidden development source map reference",
                    encoding,
                )

        norm = _normalize_slashes(text)

        for m in _PRIVATE_HEADER_RE.finditer(norm):
            self.add(
                "PRIVATE_HEADER_LEAK",
                "private_header",
                location,
                m.group(0),
                "forbidden private or development-only header reference",
                encoding,
            )

        matched_explicit_spans: list[tuple[int, int]] = []
        for m in _EXPLICIT_LOCAL_PATH_RE.finditer(norm):
            matched_explicit_spans.append(m.span())
            self.add(
                "LOCAL_WORKSPACE_PATH",
                "local_path",
                location,
                m.group(0),
                "forbidden local workspace or user profile path",
                encoding,
            )

        for m in _GENERIC_WIN_PATH_RE.finditer(norm):
            s, e = m.span()
            if any(es <= s and e <= ee or (s <= es and ee <= e) for es, ee in matched_explicit_spans):
                continue
            self.add(
                "LOCAL_WORKSPACE_PATH",
                "local_path",
                location,
                m.group(0),
                "forbidden local Windows build path",
                encoding,
            )

        for m in _POSIX_HOME_PATH_RE.finditer(norm):
            self.add(
                "LOCAL_WORKSPACE_PATH",
                "local_path",
                location,
                m.group(0),
                "forbidden local POSIX home directory path",
                encoding,
            )

        if self._extra_prefixes:
            lowered = norm.casefold()
            for prefix in self._extra_prefixes:
                if prefix in lowered:
                    self.add(
                        "LOCAL_WORKSPACE_PATH",
                        "local_path",
                        location,
                        prefix,
                        "forbidden caller-specified local workspace prefix",
                        encoding,
                    )

    def scan_binary_strings(self, data: bytes, location: str) -> None:
        """Extract ASCII/UTF-8 and UTF-16LE printable runs from binary data and scan them."""
        for m in _ASCII_RUN_RE.finditer(data):
            text = m.group(0).decode("ascii", errors="ignore")
            self.scan_text(text, location, encoding="ascii")

        for m in _UTF16LE_RUN_RE.finditer(data):
            text = m.group(0).decode("utf-16-le", errors="ignore")
            self.scan_text(text, location, encoding="utf-16-le")

    def check_filename(self, rel_path: str) -> None:
        """Check whether an entry filename itself is a forbidden development artifact."""
        posix = PurePosixPath(rel_path)
        name_lower = posix.name.lower()
        rel_lower = rel_path.lower()

        if name_lower in _FORBIDDEN_DEV_FILENAMES:
            self.add(
                "SOURCES_JSON_FILE",
                "sources_json",
                rel_path,
                posix.name,
                "forbidden development sources.json packaged in shipping artifact",
                "path",
            )

        for suffix in _FORBIDDEN_DEV_SUFFIXES:
            if name_lower.endswith(suffix):
                cat = "sources_json" if suffix.endswith(".map") or suffix == ".debug.wasm" else "dev_debug_artifact"
                self.add(
                    "FORBIDDEN_DEV_FILE",
                    cat,
                    rel_path,
                    posix.name,
                    f"forbidden development/debug file ({suffix}) packaged in shipping artifact",
                    "path",
                )

        if posix.suffix.lower() in _HEADER_SUFFIXES:
            self.add(
                "PRIVATE_HEADER_FILE",
                "private_header",
                rel_path,
                posix.name,
                "C/C++ header file must not be packaged in shipping artifact",
                "path",
            )

        if any(part.lower().endswith(".dsym") for part in posix.parts):
            self.add(
                "DSYM_BUNDLE_FILE",
                "dev_debug_artifact",
                rel_path,
                rel_path,
                "debug symbol bundle (.dSYM) must not be packaged in shipping IPA",
                "path",
            )

        if "nova_trace" in name_lower or "novatrace" in name_lower:
            self.add(
                "NOVA_TRACE_FILE",
                "nova_trace",
                rel_path,
                posix.name,
                "forbidden NovaTrace library/file packaged in shipping artifact",
                "path",
            )

        if "novainspect" in rel_lower:
            self.add(
                "DEV_INSPECT_FILE",
                "dev_inspect",
                rel_path,
                posix.name,
                "forbidden novaInspect file packaged in shipping artifact",
                "path",
            )

    def check_delivery_json(self, raw: bytes, location: str) -> None:
        """Strictly parse delivery.json and verify shipping profile / absence of sourceMap."""
        doc = _load_json_strict(raw, location)
        if not isinstance(doc, dict):
            raise AuditInputError(f"delivery.json must be a JSON object: {location}")
        if "sourceMap" in doc:
            self.add(
                "DELIVERY_SOURCE_MAP",
                "sources_json",
                location,
                "sourceMap",
                "shipping delivery.json must not contain a sourceMap entry",
                "json",
            )
        profile = doc.get("profile")
        if profile is not None and profile != "shipping":
            self.add(
                "DELIVERY_NON_SHIPPING_PROFILE",
                "sources_json",
                location,
                f"profile={profile!r}",
                "shipping delivery.json must declare profile='shipping'",
                "json",
            )
        abi = doc.get("abi")
        if isinstance(abi, bool):
            raise AuditInputError(f"delivery.json abi must not be boolean: {location}")


# ---------------------------------------------------------------------------
# Pure-Python Binary Parsers: PE, WebAssembly, ELF, Mach-O
# ---------------------------------------------------------------------------


def _parse_pe(data: bytes, location: str) -> dict[str, object]:
    """Parse Windows PE32/PE32+ headers, imports, exports, and CodeView PDB paths."""
    if len(data) < 64 or data[:2] != b"MZ":
        raise AuditInputError(f"{location}: not a valid Windows PE file (missing MZ header)")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if e_lfanew + 24 > len(data) or data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        raise AuditInputError(f"{location}: invalid or truncated PE signature at offset {e_lfanew}")

    coff_off = e_lfanew + 4
    machine, num_sections, _ts, _sym_ptr, _num_syms, size_opt, _chars = struct.unpack_from(
        "<HHIIIHH", data, coff_off
    )
    opt_off = coff_off + 20
    if opt_off + size_opt > len(data) or size_opt < 2:
        raise AuditInputError(f"{location}: truncated PE optional header")

    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x20B:
        pe_kind = "PE32+"
        dd_count_off, dd_off = opt_off + 108, opt_off + 112
        thunk_fmt, thunk_size, ordinal_flag = "<Q", 8, 1 << 63
    elif magic == 0x10B:
        pe_kind = "PE32"
        dd_count_off, dd_off = opt_off + 92, opt_off + 96
        thunk_fmt, thunk_size, ordinal_flag = "<I", 4, 1 << 31
    else:
        raise AuditInputError(f"{location}: unsupported PE optional header magic 0x{magic:04x}")

    sec_off = opt_off + size_opt
    if sec_off + num_sections * 40 > len(data):
        raise AuditInputError(f"{location}: truncated PE section table")

    sections: list[tuple[str, int, int, int, int]] = []
    for i in range(num_sections):
        s_off = sec_off + i * 40
        raw_name, vsize, vaddr, rsize, rptr = struct.unpack_from("<8sIIII", data, s_off)
        sec_name = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="replace")
        sections.append((sec_name, vaddr, vsize, rptr, rsize))

    def rva_to_offset(rva: int) -> int | None:
        if rva == 0:
            return None
        for _sname, vaddr, vsize, rptr, rsize in sections:
            span = max(vsize, rsize)
            if vaddr <= rva < vaddr + span:
                off = rptr + (rva - vaddr)
                if 0 <= off < len(data):
                    return off
        return None

    data_dirs: list[tuple[int, int]] = []
    if dd_count_off + 4 <= opt_off + size_opt:
        num_dd = min(struct.unpack_from("<I", data, dd_count_off)[0], 16)
        for i in range(num_dd):
            entry_off = dd_off + i * 8
            if entry_off + 8 <= opt_off + size_opt:
                data_dirs.append(struct.unpack_from("<II", data, entry_off))

    exports: list[str] = []
    if len(data_dirs) > 0 and data_dirs[0][0] != 0:
        exp_off = rva_to_offset(data_dirs[0][0])
        if exp_off is not None and exp_off + 40 <= len(data):
            num_names = min(struct.unpack_from("<I", data, exp_off + 24)[0], MAX_PE_TABLE_ENTRIES)
            names_rva = struct.unpack_from("<I", data, exp_off + 32)[0]
            names_off = rva_to_offset(names_rva)
            if names_off is not None:
                for i in range(num_names):
                    pos = names_off + i * 4
                    if pos + 4 > len(data):
                        break
                    nrva = struct.unpack_from("<I", data, pos)[0]
                    noff = rva_to_offset(nrva)
                    if noff is not None:
                        s = _read_cstr(data, noff)
                        if s:
                            exports.append(s)

    import_dlls: list[str] = []
    import_symbols: list[str] = []
    if len(data_dirs) > 1 and data_dirs[1][0] != 0:
        imp_off = rva_to_offset(data_dirs[1][0])
        if imp_off is not None:
            for i in range(MAX_PE_TABLE_ENTRIES):
                desc_off = imp_off + i * 20
                if desc_off + 20 > len(data):
                    break
                orig_ft, _ts, _fwd, name_rva, ft = struct.unpack_from("<IIIII", data, desc_off)
                if orig_ft == 0 and name_rva == 0 and ft == 0:
                    break
                dll_off = rva_to_offset(name_rva)
                if dll_off is not None:
                    dll = _read_cstr(data, dll_off)
                    if dll:
                        import_dlls.append(dll)
                thunk_rva = orig_ft or ft
                thunk_off = rva_to_offset(thunk_rva)
                if thunk_off is not None:
                    for j in range(MAX_PE_TABLE_ENTRIES):
                        tpos = thunk_off + j * thunk_size
                        if tpos + thunk_size > len(data):
                            break
                        val = struct.unpack_from(thunk_fmt, data, tpos)[0]
                        if val == 0:
                            break
                        if val & ordinal_flag:
                            continue
                        hint_name_off = rva_to_offset(val & 0xFFFFFFFF)
                        if hint_name_off is not None and hint_name_off + 2 < len(data):
                            sym = _read_cstr(data, hint_name_off + 2)
                            if sym:
                                import_symbols.append(sym)

    pdb_paths: list[str] = []
    if len(data_dirs) > 6 and data_dirs[6][0] != 0 and data_dirs[6][1] >= 28:
        dbg_off = rva_to_offset(data_dirs[6][0])
        dbg_size = data_dirs[6][1]
        if dbg_off is not None:
            count = min(dbg_size // 28, 64)
            for i in range(count):
                entry = dbg_off + i * 28
                if entry + 28 > len(data):
                    break
                dbg_type = struct.unpack_from("<I", data, entry + 12)[0]
                raw_sz = struct.unpack_from("<I", data, entry + 16)[0]
                raw_ptr = struct.unpack_from("<I", data, entry + 24)[0]
                if dbg_type == 2 and raw_ptr + raw_sz <= len(data) and raw_sz > 24:
                    cv = data[raw_ptr : raw_ptr + raw_sz]
                    if cv[:4] == b"RSDS":
                        pdb = _read_cstr(cv, 24)
                        if pdb:
                            pdb_paths.append(pdb)
                    elif cv[:4] == b"NB10" and len(cv) > 16:
                        pdb = _read_cstr(cv, 16)
                        if pdb:
                            pdb_paths.append(pdb)

    machine_names = {0x8664: "x64", 0x014C: "x86", 0xAA64: "arm64"}
    return {
        "kind": pe_kind,
        "machine": machine_names.get(machine, f"0x{machine:04x}"),
        "sections": [s[0] for s in sections],
        "importDlls": sorted(set(import_dlls)),
        "importSymbolCount": len(import_symbols),
        "importSymbols": import_symbols,
        "exports": exports,
        "pdbPaths": pdb_paths,
    }


def _parse_wasm(data: bytes, location: str) -> dict[str, object]:
    """Parse WebAssembly v1 module sections: imports, exports, and custom sections."""
    if len(data) < 8 or data[:8] != b"\x00asm\x01\x00\x00\x00":
        raise AuditInputError(f"{location}: invalid WebAssembly v1 header")
    cursor = 8

    def take(size: int) -> bytes:
        nonlocal cursor
        if size < 0 or cursor + size > len(data):
            raise AuditInputError(f"{location}: truncated WebAssembly section at offset {cursor}")
        chunk = data[cursor : cursor + size]
        cursor += size
        return chunk

    def u32() -> int:
        value = 0
        for shift in range(0, 35, 7):
            byte = take(1)[0]
            value |= (byte & 0x7F) << shift
            if byte < 0x80:
                if value >= (1 << 32):
                    raise AuditInputError(f"{location}: WebAssembly u32 overflow")
                return value
        raise AuditInputError(f"{location}: invalid WebAssembly LEB128 u32")

    def read_str() -> str:
        length = u32()
        return take(length).decode("utf-8", errors="replace")

    def skip_limits() -> None:
        flags = take(1)[0]
        u32()  # min
        if flags & 0x01:
            u32()  # max

    imports: list[str] = []
    exports: list[str] = []
    custom_sections: list[str] = []
    source_mapping_urls: list[str] = []
    saw_exports = False

    while cursor < len(data):
        sec_id = take(1)[0]
        sec_size = u32()
        sec_start = cursor
        sec_end = sec_start + sec_size
        if sec_end > len(data):
            raise AuditInputError(f"{location}: truncated WebAssembly section {sec_id}")

        if sec_id == 0:  # Custom section
            name = read_str()
            if cursor > sec_end:
                raise AuditInputError(f"{location}: malformed WebAssembly custom section name")
            custom_sections.append(name)
            if name == "sourceMappingURL" and cursor < sec_end:
                url = read_str()
                if cursor > sec_end:
                    raise AuditInputError(f"{location}: malformed sourceMappingURL custom section")
                source_mapping_urls.append(url)
            cursor = sec_end
        elif sec_id == 2:  # Import section
            count = u32()
            for _ in range(count):
                mod = read_str()
                field = read_str()
                kind = take(1)[0]
                if kind == 0:  # func
                    u32()
                elif kind == 1:  # table
                    take(1)
                    skip_limits()
                elif kind == 2:  # memory
                    skip_limits()
                elif kind == 3:  # global
                    take(2)
                elif kind == 4:  # tag
                    take(1)
                    u32()
                else:
                    cursor = sec_end
                    break
                imports.append(f"{mod}.{field}")
            cursor = sec_end
        elif sec_id == 7:  # Export section
            if saw_exports:
                raise AuditInputError(f"{location}: duplicate WebAssembly export section")
            saw_exports = True
            count = u32()
            for _ in range(count):
                name = read_str()
                take(1)  # kind
                u32()  # index
                exports.append(name)
            if cursor != sec_end:
                raise AuditInputError(f"{location}: malformed WebAssembly export section length")
        else:
            cursor = sec_end

    return {
        "imports": imports,
        "exports": exports,
        "customSections": custom_sections,
        "sourceMappingUrls": source_mapping_urls,
    }


def _parse_elf(data: bytes, location: str) -> dict[str, object]:
    """Parse ELF32/ELF64 header, DT_NEEDED shared libraries, and symbol tables."""
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise AuditInputError(f"{location}: not a valid ELF binary")
    ei_class = data[4]
    ei_data = data[5]
    if ei_class not in (1, 2) or ei_data not in (1, 2):
        raise AuditInputError(f"{location}: unsupported ELF class/endian ({ei_class}/{ei_data})")
    endian = "<" if ei_data == 1 else ">"

    if ei_class == 2:
        if len(data) < 64:
            raise AuditInputError(f"{location}: truncated ELF64 header")
        e_machine = struct.unpack_from(endian + "H", data, 18)[0]
        e_shoff = struct.unpack_from(endian + "Q", data, 40)[0]
        e_shentsize, e_shnum = struct.unpack_from(endian + "HH", data, 58)
    else:
        e_machine = struct.unpack_from(endian + "H", data, 18)[0]
        e_shoff = struct.unpack_from(endian + "I", data, 32)[0]
        e_shentsize, e_shnum = struct.unpack_from(endian + "HH", data, 46)

    sections: list[tuple[int, int, int, int]] = []  # (sh_type, sh_offset, sh_size, sh_link)
    if e_shoff and e_shnum and e_shentsize:
        if e_shoff + e_shnum * e_shentsize <= len(data):
            for i in range(e_shnum):
                off = e_shoff + i * e_shentsize
                if ei_class == 2 and e_shentsize >= 64:
                    sh_type = struct.unpack_from(endian + "I", data, off + 4)[0]
                    sh_offset, sh_size = struct.unpack_from(endian + "QQ", data, off + 24)
                    sh_link = struct.unpack_from(endian + "I", data, off + 40)[0]
                elif ei_class == 1 and e_shentsize >= 40:
                    sh_type = struct.unpack_from(endian + "I", data, off + 4)[0]
                    sh_offset, sh_size, sh_link = struct.unpack_from(endian + "III", data, off + 16)
                else:
                    break
                sections.append((sh_type, sh_offset, sh_size, sh_link))

    symbols: list[str] = []
    needed: list[str] = []

    def get_strtab(link: int) -> bytes:
        if 0 <= link < len(sections):
            _t, soff, ssz, _l = sections[link]
            if soff + ssz <= len(data):
                return data[soff : soff + ssz]
        return b""

    for sh_type, sh_offset, sh_size, sh_link in sections:
        if sh_offset + sh_size > len(data):
            continue
        if sh_type in (2, 11):  # SHT_SYMTAB, SHT_DYNSYM
            strtab = get_strtab(sh_link)
            ent_size = 24 if ei_class == 2 else 16
            count = min(sh_size // ent_size, MAX_ELF_SYMBOLS)
            for i in range(count):
                st_name = struct.unpack_from(endian + "I", data, sh_offset + i * ent_size)[0]
                if st_name and st_name < len(strtab):
                    sym = _read_cstr(strtab, st_name)
                    if sym:
                        symbols.append(sym)
        elif sh_type == 6:  # SHT_DYNAMIC
            strtab = get_strtab(sh_link)
            ent_size = 16 if ei_class == 2 else 8
            fmt = endian + ("qQ" if ei_class == 2 else "iI")
            count = min(sh_size // ent_size, 4096)
            for i in range(count):
                d_tag, d_val = struct.unpack_from(fmt, data, sh_offset + i * ent_size)
                if d_tag == 0:
                    break
                if d_tag == 1 and d_val < len(strtab):  # DT_NEEDED
                    lib = _read_cstr(strtab, d_val)
                    if lib:
                        needed.append(lib)

    machine_names = {183: "aarch64", 40: "arm", 62: "x86_64", 3: "x86"}
    return {
        "class": 64 if ei_class == 2 else 32,
        "machine": machine_names.get(e_machine, str(e_machine)),
        "needed": sorted(set(needed)),
        "symbolCount": len(symbols),
        "symbols": symbols,
    }


def _parse_macho_slice(data: bytes, location: str) -> dict[str, object]:
    if len(data) < 28:
        raise AuditInputError(f"{location}: truncated Mach-O binary")
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic == 0xFEEDFACF:
        endian, is64, hdr_size = "<", True, 32
    elif magic == 0xCFFAEDFE:
        endian, is64, hdr_size = ">", True, 32
    elif magic == 0xFEEDFACE:
        endian, is64, hdr_size = "<", False, 28
    elif magic == 0xCEFAEDFE:
        endian, is64, hdr_size = ">", False, 28
    else:
        raise AuditInputError(f"{location}: invalid Mach-O magic 0x{magic:08x}")

    if len(data) < hdr_size:
        raise AuditInputError(f"{location}: truncated Mach-O header")
    cputype, _cpusubtype, _filetype, ncmds, sizeofcmds = struct.unpack_from(endian + "IIIII", data, 4)
    if hdr_size + sizeofcmds > len(data):
        raise AuditInputError(f"{location}: Mach-O load commands exceed file size")

    dylibs: list[str] = []
    rpaths: list[str] = []
    symbols: list[str] = []

    cursor = hdr_size
    for _ in range(min(ncmds, 4096)):
        if cursor + 8 > hdr_size + sizeofcmds:
            break
        cmd, cmdsize = struct.unpack_from(endian + "II", data, cursor)
        if cmdsize < 8 or cursor + cmdsize > hdr_size + sizeofcmds:
            raise AuditInputError(f"{location}: malformed Mach-O load command size {cmdsize}")

        if cmd == 0x2 and cmdsize >= 24:  # LC_SYMTAB
            symoff, nsyms, stroff, strsize = struct.unpack_from(endian + "IIII", data, cursor + 8)
            nlist_size = 16 if is64 else 12
            if stroff + strsize <= len(data) and symoff + min(nsyms, MAX_MACHO_SYMBOLS) * nlist_size <= len(data):
                strtab = data[stroff : stroff + strsize]
                for i in range(min(nsyms, MAX_MACHO_SYMBOLS)):
                    n_strx = struct.unpack_from(endian + "I", data, symoff + i * nlist_size)[0]
                    if n_strx and n_strx < len(strtab):
                        sym = _read_cstr(strtab, n_strx)
                        if sym:
                            symbols.append(sym)
        elif cmd in (0xC, 0x80000018, 0x8000001F) and cmdsize >= 24:  # LC_LOAD*_DYLIB
            name_off = struct.unpack_from(endian + "I", data, cursor + 8)[0]
            if 8 <= name_off < cmdsize:
                lib = _read_cstr(data[cursor : cursor + cmdsize], name_off)
                if lib:
                    dylibs.append(lib)
        elif cmd == 0x8000001C and cmdsize >= 12:  # LC_RPATH
            path_off = struct.unpack_from(endian + "I", data, cursor + 8)[0]
            if 8 <= path_off < cmdsize:
                rp = _read_cstr(data[cursor : cursor + cmdsize], path_off)
                if rp:
                    rpaths.append(rp)
        cursor += cmdsize

    cpu_names = {0x0100000C: "arm64", 0x01000007: "x86_64", 0x0000000C: "arm"}
    return {
        "arch": cpu_names.get(cputype, f"0x{cputype:08x}"),
        "dylibs": sorted(set(dylibs)),
        "rpaths": rpaths,
        "symbolCount": len(symbols),
        "symbols": symbols,
    }


def _parse_macho(data: bytes, location: str) -> dict[str, object]:
    """Parse single-architecture or Universal (FAT) Mach-O binaries."""
    if len(data) < 8:
        raise AuditInputError(f"{location}: truncated Mach-O binary")
    be_magic = struct.unpack_from(">I", data, 0)[0]
    if be_magic == 0xCAFEBABE:  # Universal FAT (32-bit offsets)
        nfat = struct.unpack_from(">I", data, 4)[0]
        if nfat == 0 or nfat > 16 or 8 + nfat * 20 > len(data):
            raise AuditInputError(f"{location}: invalid FAT Mach-O header")
        slices = []
        for i in range(nfat):
            _cpu, _sub, offset, size, _align = struct.unpack_from(">IIIII", data, 8 + i * 20)
            if offset + size > len(data):
                raise AuditInputError(f"{location}: FAT Mach-O slice {i} out of bounds")
            slices.append(_parse_macho_slice(data[offset : offset + size], f"{location}[slice {i}]"))
        return {
            "universal": True,
            "architectures": [s["arch"] for s in slices],
            "dylibs": sorted({d for s in slices for d in s["dylibs"]}),
            "rpaths": [r for s in slices for r in s["rpaths"]],
            "symbols": [sym for s in slices for sym in s["symbols"]],
        }
    parsed = _parse_macho_slice(data, location)
    return {
        "universal": False,
        "architectures": [parsed["arch"]],
        "dylibs": parsed["dylibs"],
        "rpaths": parsed["rpaths"],
        "symbols": parsed["symbols"],
    }


# ---------------------------------------------------------------------------
# Third-party runtime provenance verification (opt-in, cryptographically pinned)
# ---------------------------------------------------------------------------


def _validate_provenance_artifact_name(base_lower: str, rel: str) -> None:
    if (
        base_lower in _FORBIDDEN_PROVENANCE_DEBUG_NAMES
        or base_lower.startswith("mscordaccore")
        or "diasymreader" in base_lower
        or base_lower.endswith(_FORBIDDEN_PROVENANCE_DEBUG_SUFFIXES)
    ):
        raise AuditInputError(
            f"runtime provenance manifest must not exempt debug/diagnostic artifact: {rel!r}"
        )

    if (
        base_lower in _FORBIDDEN_PROVENANCE_FIRST_PARTY_NAMES
        or base_lower.startswith("libnova_")
        or (base_lower.startswith("nova_") and base_lower.endswith((".dll", ".lib")))
    ):
        raise AuditInputError(
            f"runtime provenance manifest must not exempt first-party Nova/game artifact: {rel!r}"
        )


def _is_allowed_hosted_ci_posix_prefix(norm_lower: str) -> bool:
    if "//" in norm_lower:
        return False
    stripped = norm_lower.rstrip("/")
    if any(seg in (".", "..") for seg in stripped.split("/")):
        return False
    return _HOSTED_CI_POSIX_PREFIX_RE.fullmatch(stripped) is not None


def _strip_finding_sublocation(location: str) -> str:
    for suffix in _FINDING_SUBLOCATION_SUFFIXES:
        if location.endswith(suffix):
            return location[: -len(suffix)]
    custom_idx = location.rfind("!custom:")
    if custom_idx != -1:
        return location[:custom_idx]
    return location


def _validate_provenance_rel_path(rel: object) -> str:
    if not isinstance(rel, str) or not rel:
        raise AuditInputError("runtime provenance file path must be a non-empty string")
    if "\x00" in rel or "\\" in rel or rel.startswith("/") or rel.endswith("/") or "//" in rel:
        raise AuditInputError(f"unsafe runtime provenance file path: {rel!r}")
    if _DRIVE_PREFIX_RE.match(rel):
        raise AuditInputError(f"runtime provenance file path must not contain a drive letter: {rel!r}")

    if "!" in rel:
        bang_parts = rel.split("!")
        if len(bang_parts) != 2:
            raise AuditInputError(f"unsafe nested runtime provenance file path: {rel!r}")
        outer, inner = bang_parts
        if outer != _ANDROID_ASSEMBLY_STORE_REL:
            raise AuditInputError(
                f"nested runtime provenance member only allowed under {_ANDROID_ASSEMBLY_STORE_REL!r}: {rel!r}"
            )
        if (
            "/" in inner
            or ".." in inner
            or inner.startswith(".")
            or _NESTED_DLL_NAME_RE.fullmatch(inner) is None
        ):
            raise AuditInputError(f"invalid nested assembly-store member name: {rel!r}")
        _validate_provenance_artifact_name(inner.lower(), rel)
        return rel

    parts = PurePosixPath(rel).parts
    if not parts or any(part in ("", ".", "..") for part in parts):
        raise AuditInputError(f"runtime provenance file path contains unsafe segment: {rel!r}")

    rel_lower = rel.lower()
    base_lower = PurePosixPath(rel).name.lower()

    if any(part.lower().endswith(".dsym") for part in parts):
        raise AuditInputError(
            f"runtime provenance manifest must not exempt debug/diagnostic artifact: {rel!r}"
        )
    _validate_provenance_artifact_name(base_lower, rel)

    is_ios_delivery_slot = (
        len(parts) >= 4
        and parts[0].lower() == "payload"
        and parts[1].lower().endswith(".app")
        and parts[2].lower() in ("p", "q")
    )
    if rel_lower.startswith(_FORBIDDEN_PROVENANCE_FIRST_PARTY_PREFIXES) or is_ios_delivery_slot:
        raise AuditInputError(
            f"runtime provenance manifest must not exempt first-party Nova/game artifact: {rel!r}"
        )

    return rel


def _validate_provenance_prefix(rel: str, raw_prefix: object, extra_prefixes: tuple[str, ...]) -> str:
    if not isinstance(raw_prefix, str):
        raise AuditInputError(f"runtime provenance {rel!r}: allowedPrefixes entries must be strings")
    norm = _normalize_slashes(raw_prefix.strip())
    if len(norm) < 8 or _DRIVE_ROOT_RE.fullmatch(norm) or not norm.strip("/"):
        raise AuditInputError(
            f"runtime provenance {rel!r}: allowedPrefix must be at least 8 chars and not a root: {raw_prefix!r}"
        )
    if ".." in PurePosixPath(norm).parts:
        raise AuditInputError(
            f"runtime provenance {rel!r}: allowedPrefix must not contain '..': {raw_prefix!r}"
        )

    norm_lower = norm.casefold()
    norm_dir = norm_lower.rstrip("/") + "/"
    for forbidden in _FORBIDDEN_PROVENANCE_LOCAL_PREFIXES:
        if forbidden == "/users/" and _is_allowed_hosted_ci_posix_prefix(norm_lower):
            continue
        if (
            norm_dir.startswith(forbidden)
            or forbidden.startswith(norm_lower)
            or (_DRIVE_PREFIX_RE.match(forbidden) and forbidden in norm_dir)
        ):
            raise AuditInputError(
                f"runtime provenance {rel!r}: allowedPrefix {raw_prefix!r} overlaps forbidden local path {forbidden!r}"
            )
    for extra in extra_prefixes:
        extra_dir = extra.rstrip("/") + "/"
        if norm_dir.startswith(extra_dir) or extra_dir.startswith(norm_lower):
            raise AuditInputError(
                f"runtime provenance {rel!r}: allowedPrefix {raw_prefix!r} overlaps --extra-path {extra!r}"
            )
    return norm


def _load_runtime_provenance(
    spec: tuple[str | Path, str],
    *,
    expected_target: str,
    extra_prefixes: tuple[str, ...],
) -> RuntimeProvenanceManifest:
    if isinstance(spec, (str, bytes, Path)) or len(spec) != 2:
        raise AuditInputError("runtime_provenance must be a (manifest_path, sha256) pair")
    manifest_raw, pin = spec
    if not isinstance(pin, str) or not _HEX64_RE.match(pin):
        raise AuditInputError(
            f"runtime provenance SHA-256 pin must be 64 lowercase hex characters, got {pin!r}"
        )

    manifest_path = Path(manifest_raw)
    if not manifest_path.exists():
        raise AuditInputError(f"missing runtime provenance manifest: {manifest_path}")
    _reject_symlink(manifest_path)
    if not manifest_path.is_file():
        raise AuditInputError(f"expected regular file for runtime provenance manifest: {manifest_path}")

    raw = manifest_path.read_bytes()
    actual_pin = _sha256_bytes(raw)
    if actual_pin != pin:
        raise AuditInputError(
            f"runtime provenance manifest SHA-256 mismatch for {manifest_path}: expected {pin}, got {actual_pin}"
        )

    doc = _load_json_strict(raw, str(manifest_path))
    if not isinstance(doc, dict):
        raise AuditInputError(f"runtime provenance manifest must be a JSON object: {manifest_path}")

    schema = doc.get("schema")
    if schema != RUNTIME_PROVENANCE_SCHEMA:
        raise AuditInputError(
            f"unsupported runtime provenance schema {schema!r} (expected {RUNTIME_PROVENANCE_SCHEMA!r})"
        )

    doc_target = doc.get("target")
    if not isinstance(doc_target, str) or doc_target not in _VALID_TARGETS:
        raise AuditInputError(f"invalid runtime provenance target {doc_target!r}")
    if doc_target != expected_target:
        raise AuditInputError(
            f"runtime provenance target mismatch: manifest declares {doc_target!r}, audited target is {expected_target!r}"
        )

    runtime_name = doc.get("runtimeName")
    runtime_version = doc.get("runtimeVersion")
    vendor = doc.get("vendor")
    for field_name, field_val in (
        ("runtimeName", runtime_name),
        ("runtimeVersion", runtime_version),
        ("vendor", vendor),
    ):
        if not isinstance(field_val, str) or not field_val.strip():
            raise AuditInputError(f"runtime provenance manifest missing non-empty {field_name!r}")

    raw_files = doc.get("files")
    if not isinstance(raw_files, dict) or not raw_files:
        raise AuditInputError("runtime provenance manifest 'files' must be a non-empty object")

    parsed_files: dict[str, RuntimeProvenanceFile] = {}
    seen_lower: set[str] = set()
    for rel_key, entry in raw_files.items():
        rel = _validate_provenance_rel_path(rel_key)
        rel_lower = rel.lower()
        if rel_lower in seen_lower:
            raise AuditInputError(f"duplicate case-insensitive path {rel!r} in runtime provenance manifest")
        seen_lower.add(rel_lower)

        if not isinstance(entry, dict):
            raise AuditInputError(f"runtime provenance entry for {rel!r} must be a JSON object")

        file_sha = entry.get("sha256")
        if not isinstance(file_sha, str) or not _HEX64_RE.match(file_sha):
            raise AuditInputError(
                f"runtime provenance {rel!r}: sha256 must be 64 lowercase hex characters"
            )

        allowed_rule_ids = entry.get("allowedRuleIds")
        if (
            not isinstance(allowed_rule_ids, list)
            or len(allowed_rule_ids) != 1
            or type(allowed_rule_ids[0]) is not str
            or allowed_rule_ids[0] != "LOCAL_WORKSPACE_PATH"
        ):
            raise AuditInputError(
                f"runtime provenance {rel!r}: allowedRuleIds must be strictly ['LOCAL_WORKSPACE_PATH']"
            )

        raw_prefixes = entry.get("allowedPrefixes")
        if not isinstance(raw_prefixes, list) or not raw_prefixes:
            raise AuditInputError(f"runtime provenance {rel!r}: allowedPrefixes must be a non-empty list")
        validated_prefixes = tuple(
            _validate_provenance_prefix(rel, p, extra_prefixes) for p in raw_prefixes
        )

        auth_subject: str | None = None
        if "authenticodeSubject" in entry:
            raw_subject = entry["authenticodeSubject"]
            if not isinstance(raw_subject, str) or not raw_subject.strip():
                raise AuditInputError(
                    f"runtime provenance {rel!r}: authenticodeSubject must be a non-empty string when present"
                )
            auth_subject = raw_subject

        parsed_files[rel] = RuntimeProvenanceFile(
            sha256=file_sha,
            allowed_rule_ids=("LOCAL_WORKSPACE_PATH",),
            allowed_prefixes=validated_prefixes,
            authenticode_subject=auth_subject,
        )

    return RuntimeProvenanceManifest(
        schema=RUNTIME_PROVENANCE_SCHEMA,
        manifest_sha256=pin,
        target=doc_target,
        runtime_name=str(runtime_name),
        runtime_version=str(runtime_version),
        vendor=str(vendor),
        files=parsed_files,
    )


def _apply_runtime_provenance(
    findings: list[Finding],
    *,
    file_digests: dict[str, str],
    provenance: RuntimeProvenanceManifest,
) -> tuple[list[Finding], dict[str, object]]:
    verified_files: list[str] = []
    verified_file_set: set[str] = set()
    mismatch_findings: list[Finding] = []

    for rel, entry in sorted(provenance.files.items()):
        actual_sha = file_digests.get(rel)
        if actual_sha is None:
            continue
        if actual_sha != entry.sha256:
            mismatch_findings.append(
                Finding(
                    ruleId="RUNTIME_PROVENANCE_DIGEST_MISMATCH",
                    category="runtime_provenance",
                    location=rel,
                    match=actual_sha,
                    detail=(
                        f"pinned third-party runtime binary SHA-256 mismatch for {rel}: "
                        f"expected {entry.sha256}, got {actual_sha}"
                    ),
                    encoding="sha256",
                )
            )
        else:
            verified_files.append(rel)
            verified_file_set.add(rel)

    remaining: list[Finding] = []
    verified_findings: list[dict[str, object]] = []

    for finding in findings:
        base_loc = _strip_finding_sublocation(finding.location)
        if base_loc in verified_file_set and finding.ruleId == "LOCAL_WORKSPACE_PATH":
            entry = provenance.files[base_loc]
            norm_match = _normalize_slashes(finding.match).casefold()
            if (
                finding.detail != "forbidden caller-specified local workspace prefix"
                and any(norm_match.startswith(prefix.casefold()) for prefix in entry.allowed_prefixes)
            ):
                record: dict[str, object] = finding.to_dict()
                record["runtimeName"] = provenance.runtime_name
                record["runtimeVersion"] = provenance.runtime_version
                record["vendor"] = provenance.vendor
                record["fileSha256"] = file_digests[base_loc]
                if entry.authenticode_subject is not None:
                    record["authenticodeSubject"] = entry.authenticode_subject
                verified_findings.append(record)
                continue
        remaining.append(finding)

    remaining.extend(mismatch_findings)

    provenance_report: dict[str, object] = {
        "schema": provenance.schema,
        "manifestSha256": provenance.manifest_sha256,
        "runtimeName": provenance.runtime_name,
        "runtimeVersion": provenance.runtime_version,
        "vendor": provenance.vendor,
        "verifiedFiles": verified_files,
        "verifiedFindingCount": len(verified_findings),
        "verifiedFindings": verified_findings,
    }
    return remaining, provenance_report


def load_runtime_provenance(
    spec: tuple[str | Path, str],
    *,
    expected_target: str,
    extra_prefixes: Iterable[str] | None = None,
) -> RuntimeProvenanceManifest:
    """Load and cryptographically verify a pinned third-party runtime provenance manifest."""
    return _load_runtime_provenance(
        spec,
        expected_target=expected_target,
        extra_prefixes=_normalize_extra_prefixes(extra_prefixes),
    )


def apply_runtime_provenance(
    findings: Iterable[Finding],
    *,
    file_digests: dict[str, str],
    provenance: RuntimeProvenanceManifest,
) -> tuple[list[Finding], dict[str, object]]:
    """Filter findings covered by a verified third-party runtime provenance manifest."""
    return _apply_runtime_provenance(
        list(findings),
        file_digests=file_digests,
        provenance=provenance,
    )


# ---------------------------------------------------------------------------
# Report builder
# ---------------------------------------------------------------------------


def _build_report(
    *,
    target: str,
    path: Path,
    digest: str,
    checked_files: list[str],
    metadata: dict[str, object],
    findings: list[Finding],
    runtime_provenance: dict[str, object] | None = None,
) -> dict[str, object]:
    by_category: dict[str, int] = {}
    for finding in findings:
        by_category[finding.category] = by_category.get(finding.category, 0) + 1
    report: dict[str, object] = {
        "schema": SCHEMA,
        "target": target,
        "path": str(path),
        "sha256": digest,
        "status": "PASSED" if not findings else "FAILED",
        "checkedFiles": checked_files,
        "formatMetadata": metadata,
        "findingCount": len(findings),
        "summaryByCategory": dict(sorted(by_category.items())),
        "findings": [f.to_dict() for f in findings],
    }
    if runtime_provenance is not None:
        report["runtimeProvenance"] = runtime_provenance
    return report


def _scan_pe_bytes(data: bytes, location: str, collector: _FindingCollector) -> dict[str, object]:
    pe = _parse_pe(data, location)
    for exp in pe["exports"]:
        collector.scan_text(str(exp), f"{location}!export", encoding="pe-export")
    for dll in pe["importDlls"]:
        collector.scan_text(str(dll), f"{location}!import-dll", encoding="pe-import")
    for sym in pe["importSymbols"]:
        collector.scan_text(str(sym), f"{location}!import", encoding="pe-import")
    for pdb in pe["pdbPaths"]:
        collector.scan_text(str(pdb), f"{location}!pdb", encoding="pe-codeview")
    collector.scan_binary_strings(data, location)
    return {
        "kind": pe["kind"],
        "machine": pe["machine"],
        "sections": pe["sections"],
        "importDlls": pe["importDlls"],
        "importSymbolCount": pe["importSymbolCount"],
        "exportCount": len(pe["exports"]),
        "pdbPaths": pe["pdbPaths"],
    }


# ---------------------------------------------------------------------------
# Platform Auditors
# ---------------------------------------------------------------------------


def audit_windows_pe(
    path: Path,
    *,
    extra_paths: Iterable[str] | None = None,
    runtime_provenance: tuple[str | Path, str] | None = None,
) -> dict[str, object]:
    """Audit a Windows PE (.exe) binary or Windows shipping deployment directory."""
    path = Path(path)
    if not path.exists():
        raise AuditInputError(f"missing Windows artifact: {path}")
    _reject_symlink(path)
    extra_prefixes = _normalize_extra_prefixes(extra_paths)
    provenance = (
        _load_runtime_provenance(runtime_provenance, expected_target="windows", extra_prefixes=extra_prefixes)
        if runtime_provenance is not None
        else None
    )
    collector = _FindingCollector(extra_prefixes)

    if path.is_file():
        data = path.read_bytes()
        file_sha = _sha256_bytes(data)
        collector.check_filename(path.name)
        pe_meta = _scan_pe_bytes(data, path.name, collector)
        findings = collector.findings
        provenance_report: dict[str, object] | None = None
        if provenance is not None:
            findings, provenance_report = _apply_runtime_provenance(
                findings,
                file_digests={path.name: file_sha},
                provenance=provenance,
            )
        return _build_report(
            target="windows",
            path=path.resolve(),
            digest=file_sha,
            checked_files=[path.name],
            metadata={"pe": {path.name: pe_meta}},
            findings=findings,
            runtime_provenance=provenance_report,
        )

    entries = _walk_directory(path)
    if not entries:
        raise AuditInputError(f"empty Windows deployment directory: {path}")

    pe_metas: dict[str, object] = {}
    checked: list[str] = []
    file_digests: dict[str, str] = {}
    manifest_hasher = hashlib.sha256()

    for rel, file_path in entries:
        checked.append(rel)
        data = file_path.read_bytes()
        file_sha = _sha256_bytes(data)
        file_digests[rel] = file_sha
        manifest_hasher.update(f"{rel}:{file_sha}\n".encode("utf-8"))
        collector.check_filename(rel)
        suffix = file_path.suffix.lower()
        name_lower = file_path.name.lower()

        if suffix == ".exe":
            pe_metas[rel] = _scan_pe_bytes(data, rel, collector)
        elif suffix == ".dll":
            if len(data) >= 64 and data[:2] == b"MZ":
                pe_metas[rel] = _scan_pe_bytes(data, rel, collector)
            else:
                collector.scan_binary_strings(data, rel)
        elif name_lower == "delivery.json":
            collector.check_delivery_json(data, rel)
            collector.scan_text(data.decode("utf-8-sig", errors="replace"), rel)
        elif suffix == ".json":
            _load_json_strict(data, rel)
            collector.scan_text(data.decode("utf-8-sig", errors="replace"), rel)
        elif suffix in _WEB_TEXT_SUFFIXES:
            collector.scan_text(data.decode("utf-8", errors="replace"), rel)
        else:
            collector.scan_binary_strings(data, rel)

    if not any(rel.lower().endswith(".exe") for rel in checked):
        raise AuditInputError(f"Windows deployment directory contains no .exe binary: {path}")

    findings = collector.findings
    provenance_report = None
    if provenance is not None:
        findings, provenance_report = _apply_runtime_provenance(
            findings,
            file_digests=file_digests,
            provenance=provenance,
        )

    return _build_report(
        target="windows",
        path=path.resolve(),
        digest=manifest_hasher.hexdigest(),
        checked_files=checked,
        metadata={"pe": pe_metas},
        findings=findings,
        runtime_provenance=provenance_report,
    )


def audit_web_dir(
    path: Path,
    *,
    extra_paths: Iterable[str] | None = None,
    runtime_provenance: tuple[str | Path, str] | None = None,
) -> dict[str, object]:
    """Audit a Web shipping deployment directory (.wasm / .js / .html / .json)."""
    path = Path(path)
    entries = _walk_directory(path)
    if not entries:
        raise AuditInputError(f"empty Web deployment directory: {path}")

    extra_prefixes = _normalize_extra_prefixes(extra_paths)
    provenance = (
        _load_runtime_provenance(runtime_provenance, expected_target="web", extra_prefixes=extra_prefixes)
        if runtime_provenance is not None
        else None
    )
    collector = _FindingCollector(extra_prefixes)
    checked: list[str] = []
    file_digests: dict[str, str] = {}
    wasm_metas: dict[str, object] = {}
    manifest_hasher = hashlib.sha256()

    def scan_wasm_payload(data: bytes, location: str) -> dict[str, object]:
        wasm = _parse_wasm(data, location)
        for imp in wasm["imports"]:
            collector.scan_text(str(imp), f"{location}!import", encoding="wasm-import")
        for exp in wasm["exports"]:
            collector.scan_text(str(exp), f"{location}!export", encoding="wasm-export")
        for url in wasm["sourceMappingUrls"]:
            collector.add(
                "WASM_SOURCE_MAPPING_URL",
                "sources_json",
                f"{location}!custom:sourceMappingURL",
                str(url),
                "shipping WebAssembly must not embed a sourceMappingURL custom section",
                "wasm-custom",
            )
        for sec_name in wasm["customSections"]:
            if str(sec_name).startswith(".debug_"):
                collector.add(
                    "WASM_DWARF_DEBUG_SECTION",
                    "dev_debug_artifact",
                    f"{location}!custom:{sec_name}",
                    str(sec_name),
                    "shipping WebAssembly must not embed DWARF debug sections",
                    "wasm-custom",
                )
        collector.scan_binary_strings(data, location)
        return {
            "importCount": len(wasm["imports"]),
            "exportCount": len(wasm["exports"]),
            "customSections": wasm["customSections"],
            "sourceMappingUrls": wasm["sourceMappingUrls"],
        }

    for rel, file_path in entries:
        checked.append(rel)
        raw = file_path.read_bytes()
        file_sha = _sha256_bytes(raw)
        file_digests[rel] = file_sha
        manifest_hasher.update(f"{rel}:{file_sha}\n".encode("utf-8"))
        collector.check_filename(rel)

        name_lower = file_path.name.lower()
        suffix = file_path.suffix.lower()

        if suffix == ".gz":
            try:
                with gzip.GzipFile(fileobj=io.BytesIO(raw)) as gz:
                    decompressed = gz.read(MAX_GZIP_BYTES + 1)
            except OSError as exc:
                raise AuditInputError(f"corrupt gzip file {rel}: {exc}") from exc
            if len(decompressed) > MAX_GZIP_BYTES:
                raise AuditInputError(f"gzip payload exceeds size cap: {rel}")
            inner_name = rel[:-3]
            inner_suffix = PurePosixPath(inner_name).suffix.lower()
            if inner_suffix == ".wasm":
                wasm_metas[rel] = scan_wasm_payload(decompressed, rel)
            elif inner_suffix in _WEB_TEXT_SUFFIXES:
                collector.scan_text(decompressed.decode("utf-8", errors="replace"), rel, encoding="gzip-utf-8")
            else:
                collector.scan_binary_strings(decompressed, rel)
            continue

        if suffix == ".wasm":
            wasm_metas[rel] = scan_wasm_payload(raw, rel)
        elif name_lower == "delivery.json":
            collector.check_delivery_json(raw, rel)
            collector.scan_text(raw.decode("utf-8-sig", errors="replace"), rel)
        elif suffix == ".json":
            _load_json_strict(raw, rel)
            collector.scan_text(raw.decode("utf-8-sig", errors="replace"), rel)
        elif suffix in _WEB_TEXT_SUFFIXES:
            collector.scan_text(raw.decode("utf-8", errors="replace"), rel)
        else:
            collector.scan_binary_strings(raw, rel)

    has_web_payload = any(
        rel.lower().endswith((".wasm", ".js", ".html", ".htm")) for rel in checked
    )
    if not has_web_payload:
        raise AuditInputError(f"Web deployment directory contains no .wasm/.js/.html files: {path}")

    findings = collector.findings
    provenance_report: dict[str, object] | None = None
    if provenance is not None:
        findings, provenance_report = _apply_runtime_provenance(
            findings,
            file_digests=file_digests,
            provenance=provenance,
        )

    return _build_report(
        target="web",
        path=path.resolve(),
        digest=manifest_hasher.hexdigest(),
        checked_files=checked,
        metadata={"wasm": wasm_metas},
        findings=findings,
        runtime_provenance=provenance_report,
    )


def audit_android_apk(
    path: Path,
    *,
    extra_paths: Iterable[str] | None = None,
    runtime_provenance: tuple[str | Path, str] | None = None,
) -> dict[str, object]:
    """Audit an Android shipping APK archive (.apk)."""
    path = Path(path)
    if not path.exists():
        raise AuditInputError(f"missing Android APK: {path}")
    _reject_symlink(path)
    if not path.is_file():
        raise AuditInputError(f"expected APK file: {path}")

    extra_prefixes = _normalize_extra_prefixes(extra_paths)
    provenance = (
        _load_runtime_provenance(runtime_provenance, expected_target="android", extra_prefixes=extra_prefixes)
        if runtime_provenance is not None
        else None
    )
    collector = _FindingCollector(extra_prefixes)
    apk_bytes = path.read_bytes()

    try:
        zf = zipfile.ZipFile(io.BytesIO(apk_bytes), "r")
    except zipfile.BadZipFile as exc:
        raise AuditInputError(f"{path}: invalid APK ZIP archive: {exc}") from exc

    checked: list[str] = []
    file_digests: dict[str, str] = {}
    elf_metas: dict[str, object] = {}

    with zf:
        infos = _validate_zip_entries(zf, str(path))
        names = {info.filename for info in infos}
        if "AndroidManifest.xml" not in names:
            raise AuditInputError(f"{path}: APK missing AndroidManifest.xml")

        for info in sorted(infos, key=lambda item: item.filename):
            if info.is_dir():
                continue
            name = info.filename
            checked.append(name)
            collector.check_filename(name)
            data = zf.read(info)
            if provenance is not None:
                file_digests[name] = _sha256_bytes(data)
            posix = PurePosixPath(name)
            suffix = posix.suffix.lower()
            base_lower = posix.name.lower()

            if suffix == ".so" or (name.startswith("lib/") and data[:4] == b"\x7fELF"):
                elf = _parse_elf(data, name)
                for lib in elf["needed"]:
                    collector.scan_text(str(lib), f"{name}!DT_NEEDED", encoding="elf-needed")
                for sym in elf["symbols"]:
                    collector.scan_text(str(sym), f"{name}!symtab", encoding="elf-symtab")
                collector.scan_binary_strings(data, name)
                elf_metas[name] = {
                    "class": elf["class"],
                    "machine": elf["machine"],
                    "needed": elf["needed"],
                    "symbolCount": elf["symbolCount"],
                }
            elif base_lower == "delivery.json":
                collector.check_delivery_json(data, name)
                collector.scan_text(data.decode("utf-8-sig", errors="replace"), name)
            elif suffix == ".json":
                _load_json_strict(data, name)
                collector.scan_text(data.decode("utf-8-sig", errors="replace"), name)
            elif suffix in _WEB_TEXT_SUFFIXES and name != "AndroidManifest.xml":
                collector.scan_text(data.decode("utf-8", errors="replace"), name)
            else:
                # Covers AndroidManifest.xml (binary AXML with UTF-16LE), classes.dex, packs, etc.
                collector.scan_binary_strings(data, name)

    findings = collector.findings
    provenance_report: dict[str, object] | None = None
    if provenance is not None:
        findings, provenance_report = _apply_runtime_provenance(
            findings,
            file_digests=file_digests,
            provenance=provenance,
        )

    return _build_report(
        target="android",
        path=path.resolve(),
        digest=_sha256_bytes(apk_bytes),
        checked_files=checked,
        metadata={"elf": elf_metas, "entryCount": len(checked)},
        findings=findings,
        runtime_provenance=provenance_report,
    )


def audit_ios_ipa(
    path: Path,
    *,
    extra_paths: Iterable[str] | None = None,
    runtime_provenance: tuple[str | Path, str] | None = None,
) -> dict[str, object]:
    """Audit an iOS shipping IPA archive (.ipa)."""
    path = Path(path)
    if not path.exists():
        raise AuditInputError(f"missing iOS IPA: {path}")
    _reject_symlink(path)
    if not path.is_file():
        raise AuditInputError(f"expected IPA file: {path}")

    extra_prefixes = _normalize_extra_prefixes(extra_paths)
    provenance = (
        _load_runtime_provenance(runtime_provenance, expected_target="ios", extra_prefixes=extra_prefixes)
        if runtime_provenance is not None
        else None
    )
    collector = _FindingCollector(extra_prefixes)
    ipa_bytes = path.read_bytes()

    try:
        zf = zipfile.ZipFile(io.BytesIO(ipa_bytes), "r")
    except zipfile.BadZipFile as exc:
        raise AuditInputError(f"{path}: invalid IPA ZIP archive: {exc}") from exc

    checked: list[str] = []
    file_digests: dict[str, str] = {}
    macho_metas: dict[str, object] = {}
    bundle_meta: dict[str, object] = {}

    with zf:
        infos = _validate_zip_entries(zf, str(path))
        app_dirs = sorted(
            {
                f"{PurePosixPath(info.filename).parts[0]}/{PurePosixPath(info.filename).parts[1]}"
                for info in infos
                if len(PurePosixPath(info.filename).parts) >= 3
                and PurePosixPath(info.filename).parts[0] == "Payload"
                and PurePosixPath(info.filename).parts[1].endswith(".app")
            }
        )
        if len(app_dirs) != 1:
            raise AuditInputError(f"{path}: IPA must contain exactly one Payload/<App>.app bundle, found {app_dirs}")
        app_root = app_dirs[0]
        info_plist_path = f"{app_root}/Info.plist"
        names = {info.filename for info in infos}
        if info_plist_path not in names:
            raise AuditInputError(f"{path}: IPA missing {info_plist_path}")

        try:
            plist_data = plistlib.loads(zf.read(info_plist_path))
        except Exception as exc:
            raise AuditInputError(f"{path}: invalid {info_plist_path}: {exc}") from exc
        if not isinstance(plist_data, dict):
            raise AuditInputError(f"{path}: {info_plist_path} must be a dictionary")

        exec_name = plist_data.get("CFBundleExecutable")
        if not isinstance(exec_name, str) or not exec_name or "/" in exec_name or "\\" in exec_name:
            raise AuditInputError(f"{path}: {info_plist_path} missing valid CFBundleExecutable")
        exec_entry = f"{app_root}/{exec_name}"
        if exec_entry not in names:
            raise AuditInputError(f"{path}: IPA missing main executable {exec_entry}")

        bundle_meta = {
            "appBundle": app_root,
            "bundleId": plist_data.get("CFBundleIdentifier"),
            "executable": exec_name,
        }

        for info in sorted(infos, key=lambda item: item.filename):
            if info.is_dir():
                continue
            name = info.filename
            checked.append(name)
            collector.check_filename(name)
            data = zf.read(info)
            if provenance is not None:
                file_digests[name] = _sha256_bytes(data)
            posix = PurePosixPath(name)
            suffix = posix.suffix.lower()
            base_lower = posix.name.lower()

            is_macho_magic = len(data) >= 4 and struct.unpack_from("<I", data, 0)[0] in (
                0xFEEDFACF,
                0xCFFAEDFE,
                0xFEEDFACE,
                0xCEFAEDFE,
                0xBEBAFECA,
                0xCAFEBABE,
            )

            if name == exec_entry or suffix == ".dylib" or (is_macho_magic and suffix not in (".json", ".plist", ".xml")):
                macho = _parse_macho(data, name)
                for lib in macho["dylibs"]:
                    collector.scan_text(str(lib), f"{name}!LC_LOAD_DYLIB", encoding="macho-dylib")
                for rp in macho["rpaths"]:
                    collector.scan_text(str(rp), f"{name}!LC_RPATH", encoding="macho-rpath")
                for sym in macho["symbols"]:
                    collector.scan_text(str(sym), f"{name}!LC_SYMTAB", encoding="macho-symtab")
                collector.scan_binary_strings(data, name)
                macho_metas[name] = {
                    "universal": macho["universal"],
                    "architectures": macho["architectures"],
                    "dylibs": macho["dylibs"],
                    "rpaths": macho["rpaths"],
                    "symbolCount": len(macho["symbols"]),
                }
            elif suffix in (".plist", ".xcent"):
                try:
                    doc = plistlib.loads(data)
                except Exception as exc:
                    raise AuditInputError(f"{path}: invalid plist {name}: {exc}") from exc
                if isinstance(doc, dict) and doc.get("get-task-allow") is True:
                    collector.add(
                        "IOS_DEV_ENTITLEMENT",
                        "dev_inspect",
                        name,
                        "get-task-allow=true",
                        "shipping iOS bundle must not enable get-task-allow debug entitlement",
                        "plist",
                    )
                collector.scan_text(json.dumps(doc, default=str), name, encoding="plist")
            elif base_lower == "delivery.json":
                collector.check_delivery_json(data, name)
                collector.scan_text(data.decode("utf-8-sig", errors="replace"), name)
            elif suffix == ".json":
                _load_json_strict(data, name)
                collector.scan_text(data.decode("utf-8-sig", errors="replace"), name)
            elif suffix in _WEB_TEXT_SUFFIXES:
                collector.scan_text(data.decode("utf-8", errors="replace"), name)
            else:
                collector.scan_binary_strings(data, name)

    findings = collector.findings
    provenance_report: dict[str, object] | None = None
    if provenance is not None:
        findings, provenance_report = _apply_runtime_provenance(
            findings,
            file_digests=file_digests,
            provenance=provenance,
        )

    return _build_report(
        target="ios",
        path=path.resolve(),
        digest=_sha256_bytes(ipa_bytes),
        checked_files=checked,
        metadata={"bundle": bundle_meta, "macho": macho_metas, "entryCount": len(checked)},
        findings=findings,
        runtime_provenance=provenance_report,
    )


# ---------------------------------------------------------------------------
# Auto-detection & unified entry points
# ---------------------------------------------------------------------------


def detect_target(path: Path) -> str:
    path = Path(path)
    if not path.exists():
        raise AuditInputError(f"missing artifact path: {path}")
    _reject_symlink(path)
    if path.is_file():
        suffix = path.suffix.lower()
        if suffix == ".exe":
            return "windows"
        if suffix == ".apk":
            return "android"
        if suffix == ".ipa":
            return "ios"
        raise AuditInputError(f"cannot auto-detect target from file extension: {path.name}")
    if path.is_dir():
        entries = _walk_directory(path)
        has_exe = any(rel.lower().endswith(".exe") for rel, _ in entries)
        has_web = any(rel.lower().endswith((".wasm", ".html", ".htm")) for rel, _ in entries)
        if has_exe and not has_web:
            return "windows"
        if has_web and not has_exe:
            return "web"
        raise AuditInputError(f"cannot uniquely auto-detect directory target for {path}; pass --target")
    raise AuditInputError(f"unsupported path type: {path}")


def audit_target(
    path: Path,
    target: str = "auto",
    *,
    extra_paths: Iterable[str] | None = None,
    runtime_provenance: tuple[str | Path, str] | None = None,
) -> dict[str, object]:
    resolved_target = detect_target(path) if target == "auto" else target
    dispatch = {
        "windows": audit_windows_pe,
        "web": audit_web_dir,
        "android": audit_android_apk,
        "ios": audit_ios_ipa,
    }
    if resolved_target not in dispatch:
        raise AuditInputError(f"unsupported target {resolved_target!r}")
    return dispatch[resolved_target](
        path,
        extra_paths=extra_paths,
        runtime_provenance=runtime_provenance,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--target",
        default="auto",
        choices=("auto", "windows", "web", "android", "ios"),
        help="artifact platform to audit (default: auto-detect)",
    )
    parser.add_argument("--input", type=Path, required=True, help="path to .exe, web dir, .apk, or .ipa")
    parser.add_argument("--out", type=Path, help="optional path to write JSON audit report")
    parser.add_argument(
        "--extra-path",
        action="append",
        default=[],
        help="additional local workspace path prefix to reject (repeatable)",
    )
    parser.add_argument(
        "--runtime-provenance",
        nargs=2,
        metavar=("MANIFEST", "SHA256"),
        default=None,
        help="opt-in SHA-256 pinned third-party runtime provenance manifest",
    )
    parser.add_argument("--quiet", action="store_true", help="suppress stdout JSON report")
    args = parser.parse_args(argv)

    provenance_arg = tuple(args.runtime_provenance) if args.runtime_provenance is not None else None
    try:
        report = audit_target(
            args.input,
            args.target,
            extra_paths=args.extra_path,
            runtime_provenance=provenance_arg,
        )
    except AuditInputError as exc:
        print(f"shipping_isolation error: {exc}", file=sys.stderr)
        return 2

    rendered = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(rendered, encoding="utf-8")
    if not args.quiet:
        sys.stdout.write(rendered)

    return 0 if report["status"] == "PASSED" else 1


if __name__ == "__main__":
    raise SystemExit(main())
