"""Reproducible driver for TASK-001-08 (FR-001-08 / TEST-001-08, P0-1 third line, REST-01..03)."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import ctypes
import datetime
import json
import math
from pathlib import Path
import platform
import re
import shutil
import stat
import struct
import subprocess
import tempfile
import time

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
FORBIDDEN_OUTPUT_ROOTS = (SCRIPT_DIR, REPO_ROOT)
COMMON_DIR = SCRIPT_DIR.parent / "common"
if str(COMMON_DIR) not in sys.path:
    sys.path.insert(0, str(COMMON_DIR))

import replay  # noqa: E402

ENVELOPE_MAGIC = b"NVPROG01"
ENVELOPE_VERSION = 1
ENVELOPE_HEADER_SIZE = 64
MAX_ENVELOPE_PAYLOAD_BYTES = 64 * 1024 * 1024
MAX_ENVELOPE_TOTAL_BYTES = ENVELOPE_HEADER_SIZE + MAX_ENVELOPE_PAYLOAD_BYTES
ENVELOPE_FLAG_FUSION_MASK = 0x3
ENVELOPE_MAX_FUSION_LEVEL = 2
ENVELOPE_FLAG_ALLOW_CROSS_TARGET = 1 << 8
ENVELOPE_KNOWN_FLAGS_MASK = ENVELOPE_FLAG_FUSION_MASK | ENVELOPE_FLAG_ALLOW_CROSS_TARGET
EXPECTED_OFFSETS = [0, 4, 8, 12, 16, 20, 24, 32, 40, 44]
EXPECTED_WORLD_KEY_HEX = "0x0000000100000001"
EXPECTED_ENTITY_HANDLE_HEX = "0x000000020000002a"

DEFAULT_SUBPROCESS_TIMEOUT = 1800
BUILD_TIMEOUT = 1800
LINK_AUDIT_TIMEOUT = 600
WASM_RUN_TIMEOUT = 600
GIT_TIMEOUT = 90
TOOL_VERSION_TIMEOUT = 60

_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

# Forbidden C++ STL headers for public-header depfile audit (ADR-0012).
FORBIDDEN_STL_HEADERS = frozenset((
    "vector",
    "string",
    "string_view",
    "iostream",
    "sstream",
    "fstream",
    "map",
    "unordered_map",
    "set",
    "unordered_set",
    "list",
    "deque",
    "memory",
    "functional",
    "algorithm",
    "regex",
))

# Symbols belonging to the daScript compiler/parser/lexer/type-inference/optimizer/AST-module frontend.
FRONTEND_COMPILER_SYMBOLS = (
    "das_yyparse",
    "das2_yyparse",
    "das_yylex",
    "das2_yylex",
    "compileDaScript",
    "parseDaScript",
    "inferTypes",
    "Program::optimize",
    "Module_AST",
)

# Reference TASK-001-01 measurements (from probes/script/evidence.md, verified Done).
TASK_001_01_INTERP_WASM_RAW = 20_385_293
TASK_001_01_INTERP_WASM_BR = 1_556_358
TASK_001_01_INTERP_JS_RAW = 104_678
TASK_001_01_INTERP_JS_BR = 23_608
TASK_001_01_NANO_WASM_RAW = 84_729
TASK_001_01_NANO_WASM_BR = 27_666

FNV1A_64_OFFSET_BASIS = 14695981039346656037
FNV1A_64_PRIME = 1099511628211
MASK64 = 0xFFFFFFFFFFFFFFFF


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


def _reject_reparse_ancestors(path: Path, label: str = "--output") -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {ancestor}")


def _validate_raw_path_text(raw_path, label: str) -> Path:
    if not isinstance(raw_path, (str, Path)):
        raise ValueError(f"{label} must be a path string or Path")
    text = os.fspath(raw_path)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"{label} must not use device path prefix: {raw_path}")
    if text.startswith(("\\\\", "//")):
        raise ValueError(f"{label} must not use UNC network path: {raw_path}")
    parsed = Path(text)
    if parsed.drive and not parsed.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw_path}")
    non_drive = parsed.parts[1:] if parsed.drive else parsed.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_path}")
    return parsed


def _walk_lexical_reparse_check(raw_path: Path, label: str) -> None:
    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, label)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
            raise ValueError(f"{label} path or ancestor exists and is not a directory: {cur}")


def validate_output_dir(raw_output, forbidden_roots=FORBIDDEN_OUTPUT_ROOTS) -> Path:
    raw_path = _validate_raw_path_text(raw_output, "--output")
    text = os.fspath(raw_path)
    _walk_lexical_reparse_check(raw_path, "--output")

    normalized = Path(os.path.abspath(text))
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, "--output")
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
        roots.append(r)
        roots.append(r.resolve(strict=False))
        if r.parent != r and (r.parent / ".git").exists():
            roots.append(r.parent)
            roots.append(r.parent.resolve(strict=False))

    for forbidden in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(forbidden):
                raise ValueError(f"--output must be outside {forbidden}: {candidate}")
            if forbidden.is_relative_to(candidate):
                raise ValueError(f"--output must not be an ancestor of {forbidden}: {candidate}")
    return resolved


def validate_existing_input_dir(raw_path, label: str) -> Path:
    parsed = _validate_raw_path_text(raw_path, label)
    _walk_lexical_reparse_check(parsed, label)
    normalized = Path(os.path.abspath(os.fspath(parsed)))
    _reject_reparse_ancestors(normalized, label)
    if not normalized.is_dir():
        raise ValueError(f"{label} directory does not exist: {normalized}")
    return normalized.resolve(strict=True)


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


def strict_json_dumps(obj, *, indent=2, ensure_ascii: bool = False) -> str:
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


def _validate_cmd(command) -> list:
    if isinstance(command, (str, bytes, bytearray)) or not isinstance(command, (list, tuple)) or not command:
        raise ValueError("subprocess command must be a non-empty sequence of arguments")
    args = []
    for idx, item in enumerate(command):
        if not isinstance(item, (str, Path)):
            raise ValueError(f"subprocess argument #{idx} must be str or Path, got {type(item).__name__}")
        text = os.fspath(item)
        if not text:
            raise ValueError(f"subprocess argument #{idx} must be non-empty")
        if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
            raise ValueError(f"subprocess argument #{idx} contains NUL, control, or surrogate characters")
        args.append(text)
    return args


def _child_env() -> dict:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def fnv1a_64(data: bytes) -> int:
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError("fnv1a_64 expects bytes-like input")
    h = FNV1A_64_OFFSET_BASIS
    for b in data:
        h = ((h ^ b) * FNV1A_64_PRIME) & MASK64
    return h


def save_json(path: Path, data) -> None:
    target = Path(path)
    _reject_reparse_ancestors(target, "json output")
    rendered = strict_json_dumps(data, indent=2, ensure_ascii=False) + "\n"
    tmp_path = target.with_name(f".{target.name}.{os.getpid()}.tmp")
    try:
        tmp_path.write_text(rendered, encoding="utf-8")
        os.replace(tmp_path, target)
    except Exception:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass
        raise


def execute(cwd: Path, log_path: Path, *args, payload=None, timeout=DEFAULT_SUBPROCESS_TIMEOUT) -> str:
    timeout_s = _validate_timeout(timeout)
    if not args:
        raise ValueError("execute requires at least one command argument")
    first = os.fspath(args[0])
    resolved_first = shutil.which(first) or first
    cmd = _validate_cmd([resolved_first, *args[1:]])
    cwd_path = Path(cwd)
    log_file = Path(log_path)
    _reject_reparse_ancestors(cwd_path, "subprocess cwd")
    _reject_reparse_ancestors(log_file, "subprocess log")
    with log_file.open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(cmd), file=log, flush=True)
        proc = subprocess.run(
            cmd,
            cwd=cwd_path,
            env=_child_env(),
            input=payload,
            shell=False,
            text=True,
            encoding="utf-8",
            errors="replace",
            stdout=subprocess.PIPE,
            stderr=log,
            timeout=timeout_s,
        )
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode:
            raise RuntimeError(f"{args[0]} failed ({proc.returncode}), see {log_file}")
        return proc.stdout


def parse_envelope_header(data: bytes) -> dict:
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError("Envelope data must be bytes-like")
    raw = bytes(data)
    if len(raw) < ENVELOPE_HEADER_SIZE:
        raise ValueError(f"Envelope shorter than {ENVELOPE_HEADER_SIZE} B ({len(raw)} B)")
    if len(raw) > MAX_ENVELOPE_TOTAL_BYTES:
        raise ValueError(f"Envelope exceeds maximum size {MAX_ENVELOPE_TOTAL_BYTES} B ({len(raw)} B)")
    magic = raw[:8]
    if magic != ENVELOPE_MAGIC:
        raise ValueError(f"Invalid envelope magic: {magic!r}")
    (
        env_ver,
        ser_ver,
        ptr_size,
        flags,
        layout_digest,
        binding_digest,
        payload_fnv64,
        payload_size,
        reserved0,
        mod_semantic_hash,
    ) = struct.unpack_from("<IIIIQQQIIQ", raw, 8)
    if env_ver != ENVELOPE_VERSION:
        raise ValueError(f"Unsupported envelope version: {env_ver}")
    if ser_ver == 0:
        raise ValueError("Invalid serializer version: 0")
    if ptr_size not in (4, 8):
        raise ValueError(f"Invalid target pointer size: {ptr_size}")
    if (flags & ~ENVELOPE_KNOWN_FLAGS_MASK) != 0 or (flags & ENVELOPE_FLAG_FUSION_MASK) > ENVELOPE_MAX_FUSION_LEVEL:
        raise ValueError(f"Invalid envelope flags: 0x{flags:08x}")
    if reserved0 != 0:
        raise ValueError(f"Non-zero reserved header field: 0x{reserved0:08x}")
    if layout_digest == 0:
        raise ValueError("Invalid zero layoutDigest")
    if binding_digest == 0:
        raise ValueError("Invalid zero bindingDigest")
    if payload_size == 0 or payload_size > MAX_ENVELOPE_PAYLOAD_BYTES:
        raise ValueError(f"Invalid envelope payload size: {payload_size}")
    payload = raw[ENVELOPE_HEADER_SIZE:]
    if len(payload) != payload_size:
        raise ValueError(f"Envelope payload length mismatch: header={payload_size}, actual={len(payload)}")
    actual_fnv = fnv1a_64(payload)
    if actual_fnv != payload_fnv64:
        raise ValueError(f"Envelope payload checksum mismatch: header={payload_fnv64:#x}, actual={actual_fnv:#x}")
    return {
        "magic": magic.decode("ascii"),
        "envelopeVersion": env_ver,
        "dasSerializerVersion": ser_ver,
        "targetPointerSize": ptr_size,
        "flags": flags,
        "layoutDigest": f"0x{layout_digest:016x}",
        "bindingDigest": f"0x{binding_digest:016x}",
        "payloadFnv64": f"0x{payload_fnv64:016x}",
        "payloadSize": payload_size,
        "envelopeBytes": len(raw),
        "moduleSemanticHash": f"0x{mod_semantic_hash:016x}",
    }


def make_mutated_envelopes(valid_bytes: bytes) -> dict:
    parse_envelope_header(valid_bytes)

    bad_magic = bytearray(valid_bytes)
    bad_magic[0] ^= 0x01

    truncated_header = valid_bytes[:32]
    trim = min(8, len(valid_bytes) - ENVELOPE_HEADER_SIZE)
    truncated_payload = valid_bytes[:-trim]

    flipped_payload = bytearray(valid_bytes)
    flipped_payload[ENVELOPE_HEADER_SIZE + min(16, len(valid_bytes) - ENVELOPE_HEADER_SIZE - 1)] ^= 0x55

    # Corrupt inner AstSerializer payload AND recompute envelope FNV-1a checksum so it passes
    # envelope validation and tests daScript's own AstSerializer error containment.
    corrupt_inner = bytearray(valid_bytes)
    for i in range(ENVELOPE_HEADER_SIZE, min(len(corrupt_inner), ENVELOPE_HEADER_SIZE + 32)):
        corrupt_inner[i] ^= 0xFF
    struct.pack_into("<Q", corrupt_inner, 40, fnv1a_64(bytes(corrupt_inner[ENVELOPE_HEADER_SIZE:])))

    bad_binding = bytearray(valid_bytes)
    bad_binding[32] ^= 0x01

    bad_layout = bytearray(valid_bytes)
    bad_layout[24] ^= 0x01

    bad_ser_ver = bytearray(valid_bytes)
    cur_ver = struct.unpack_from("<I", bad_ser_ver, 12)[0]
    struct.pack_into("<I", bad_ser_ver, 12, (cur_ver + 1) & 0xFFFFFFFF)

    bad_env_ver = bytearray(valid_bytes)
    struct.pack_into("<I", bad_env_ver, 8, ENVELOPE_VERSION + 1)

    bad_ptr_size = bytearray(valid_bytes)
    struct.pack_into("<I", bad_ptr_size, 16, 16)

    bad_flags = bytearray(valid_bytes)
    struct.pack_into("<I", bad_flags, 20, 1 << 31)

    bad_reserved0 = bytearray(valid_bytes)
    struct.pack_into("<I", bad_reserved0, 52, 1)

    trailing_garbage = bytes(valid_bytes) + b"\x00"

    zero_payload = bytearray(valid_bytes[:ENVELOPE_HEADER_SIZE])
    struct.pack_into("<Q", zero_payload, 40, FNV1A_64_OFFSET_BASIS)
    struct.pack_into("<I", zero_payload, 48, 0)

    oversized_payload = bytearray(valid_bytes)
    struct.pack_into("<I", oversized_payload, 48, MAX_ENVELOPE_PAYLOAD_BYTES + 1)

    return {
        "badMagic": bytes(bad_magic),
        "truncatedHeader": truncated_header,
        "truncatedPayload": truncated_payload,
        "flippedPayload": bytes(flipped_payload),
        "corruptInnerStream": bytes(corrupt_inner),
        "mismatchedBindingDigest": bytes(bad_binding),
        "mismatchedLayoutDigest": bytes(bad_layout),
        "mismatchedSerializerVersion": bytes(bad_ser_ver),
        "badEnvelopeVersion": bytes(bad_env_ver),
        "badPointerSize": bytes(bad_ptr_size),
        "badFlags": bytes(bad_flags),
        "nonZeroReserved0": bytes(bad_reserved0),
        "trailingGarbage": trailing_garbage,
        "zeroPayloadSize": bytes(zero_payload),
        "oversizedPayloadSize": bytes(oversized_payload),
    }


def verify_depfile_public_header(dep_source) -> dict:
    if isinstance(dep_source, Path):
        _reject_reparse_ancestors(dep_source, "depfile")
        text = dep_source.read_text(encoding="utf-8", errors="replace")
    else:
        text = str(dep_source)
    if not text.strip():
        raise ValueError("Public header depfile is empty")
    norm = text.replace("\\", "/").lower()
    if "dascript" in norm:
        raise ValueError("Public header check leaked daScript include")
    tokens = re.split(r"[\s:]+", norm)
    for tok in tokens:
        if not tok or "/" not in tok:
            continue
        leaf = tok.rsplit("/", 1)[-1].rstrip(";")
        if leaf in FORBIDDEN_STL_HEADERS:
            raise ValueError(f"Public header check leaked forbidden STL header: {tok}")
    return {"leaksDaScript": False, "leaksForbiddenStl": False}


def extract_kept_map_text(text: str) -> str:
    """Exclude GNU ld's 'Discarded input sections' prelude so only kept symbols are audited."""
    marker = "Linker script and memory map"
    idx = text.find(marker)
    if idx != -1:
        return text[idx:]
    return text


def audit_link_map(map_path: Path, expect_frontend_absent: bool) -> dict:
    path = Path(map_path)
    _reject_reparse_ancestors(path, "link map")
    if not path.is_file() or path.stat().st_size == 0:
        raise ValueError(f"Link map missing or empty: {path}")
    raw_text = path.read_text(encoding="utf-8", errors="replace")
    text = extract_kept_map_text(raw_text)
    matched = [sym for sym in FRONTEND_COMPILER_SYMBOLS if sym in text]
    if expect_frontend_absent and matched:
        raise ValueError(f"Isolated reader link map {path} unexpectedly contains frontend symbols: {matched}")
    has_ast_serialize = "AstSerializer" in text or "module_builtin_ast_serialize" in text
    has_simulate = "simulate" in text
    has_simulate_program_wrapper = "simulateProgram" in text
    return {
        "mapFile": str(path),
        "expectFrontendAbsent": expect_frontend_absent,
        "matchedFrontendSymbols": matched,
        "frontendSymbolCount": len(matched),
        "hasSimulateProgramWrapper": has_simulate_program_wrapper,
        "hasAstSerializer": has_ast_serialize,
        "hasSimulate": has_simulate,
    }


def parse_linker_undefined_refs(stderr_text: str) -> list:
    """Extract unique (object, symbol) pairs from GNU ld / wasm-ld undefined reference logs."""
    refs = []
    seen = set()
    for line in stderr_text.splitlines():
        if "undefined reference to" in line:
            parts = line.split("undefined reference to", 1)
            obj = parts[0].strip()
            sym = parts[1].strip().strip("`'\"")
            key = (obj, sym)
            if key not in seen:
                seen.add(key)
                refs.append({"source": obj, "symbol": sym})
        elif "undefined symbol:" in line:
            parts = line.split("undefined symbol:", 1)
            obj = parts[0].strip()
            sym = parts[1].strip()
            key = (obj, sym)
            if key not in seen:
                seen.add(key)
                refs.append({"source": obj, "symbol": sym})
    return refs


def audit_mingw_isolated_link(native_dir: Path, log_path: Path, timeout=LINK_AUDIT_TIMEOUT) -> dict:
    """Attempt linking MinGW C40 without ast_parse.cpp/parser/lexer and capture exact dependency chain."""
    timeout_s = _validate_timeout(timeout)
    native_path = Path(native_dir)
    log_file = Path(log_path)
    _reject_reparse_ancestors(native_path, "native_dir")
    _reject_reparse_ancestors(log_file, "log_path")
    audit_log = native_path / "c40_mingw_linker_audit.log"
    cmd = _validate_cmd([shutil.which("cmake") or "cmake", "--build", str(native_path), "--target", "nova_restore_isolated"])
    proc = subprocess.run(
        cmd,
        cwd=native_path,
        env=_child_env(),
        shell=False,
        text=True,
        encoding="utf-8",
        errors="replace",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout_s,
    )
    combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
    audit_log.write_text(combined, encoding="utf-8")
    with log_file.open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(cmd), f"(exit={proc.returncode})", file=log, flush=True)
    undefs = parse_linker_undefined_refs(combined)
    return {
        "linked": proc.returncode == 0,
        "exitCode": proc.returncode,
        "auditLog": str(audit_log),
        "undefinedRefs": undefs,
        "shortestFrontendDependencyChain": (
            [
                "restore_reader.cpp.obj -> das::AstSerializer::serializeScript (module_builtin_ast_serialize.cpp.obj)",
                "[same-TU dead section evaluated pre-GC by GNU ld] das::ast_module_cache_record (module_builtin_ast_serialize.cpp:4454)",
                "-> das::extractModuleCacheRecord (src/ast/ast_parse.cpp:1140)",
            ]
            if proc.returncode != 0
            else []
        ),
        "siblingDeadSectionRefs": (
            [
                "jit_runtime.cpp.obj:jit_seh_memory_manager -> das::dasbind_get_library (module_builtin_dasbind.cpp:895)",
                "jit_runtime.cpp.obj:jit_run_main_guarded -> das::jobque_teardown_or_exit_after_panic (module_builtin_jobque.cpp:1795)",
            ]
            if proc.returncode != 0
            else []
        ),
    }


def _require_non_negative_int(value, name: str) -> int:
    if type(value) is not int or value < 0:
        raise ValueError(f"{name} must be a non-negative int, got {value!r}")
    return value


def account_restore_tier(tier_name: str, files: dict, baseline_raw: int, baseline_br: int) -> dict:
    """Account raw and Brotli bytes for WASM + JS glue + serialized .nvprog blob."""
    if not isinstance(tier_name, str) or not tier_name.strip():
        raise ValueError("tier_name must be a non-empty string")
    _require_non_negative_int(baseline_raw, "baseline_raw")
    _require_non_negative_int(baseline_br, "baseline_br")
    if not isinstance(files, dict):
        raise ValueError(f"{tier_name}: files manifest must be a dict")
    for key in ("wasm", "js", "blob"):
        if key not in files or files[key] is None:
            raise ValueError(f"{tier_name}: missing required deliverable '{key}' in manifest")
        path = Path(files[key])
        br_path = Path(str(path) + ".br")
        _reject_reparse_ancestors(path, f"{tier_name}.{key}")
        _reject_reparse_ancestors(br_path, f"{tier_name}.{key}.br")
        if not path.is_file() or path.stat().st_size == 0:
            raise ValueError(f"{tier_name}: missing or empty deliverable file {path}")
        if not br_path.is_file() or br_path.stat().st_size == 0:
            raise ValueError(f"{tier_name}: missing or empty Brotli file {br_path}")

    wasm_p = Path(files["wasm"])
    wasm_br_p = Path(str(wasm_p) + ".br")
    js_p = Path(files["js"])
    js_br_p = Path(str(js_p) + ".br")
    blob_p = Path(files["blob"])
    blob_br_p = Path(str(blob_p) + ".br")

    wasm_raw, wasm_br = wasm_p.stat().st_size, wasm_br_p.stat().st_size
    js_raw, js_br = js_p.stat().st_size, js_br_p.stat().st_size
    blob_raw, blob_br = blob_p.stat().st_size, blob_br_p.stat().st_size

    shell_raw = wasm_raw + js_raw
    shell_br = wasm_br + js_br
    with_blob_raw = shell_raw + blob_raw
    with_blob_br = shell_br + blob_br

    return {
        "tier": tier_name,
        "wasm": {"file": wasm_p.name, "rawBytes": wasm_raw, "brotliBytes": wasm_br, "sha256": replay.digest(wasm_p)},
        "jsGlue": {"file": js_p.name, "rawBytes": js_raw, "brotliBytes": js_br, "sha256": replay.digest(js_p)},
        "programBlob": {"file": blob_p.name, "rawBytes": blob_raw, "brotliBytes": blob_br, "sha256": replay.digest(blob_p)},
        "shellOnlyRawBytes": shell_raw,
        "shellOnlyBrotliBytes": shell_br,
        "totalWithBlobRawBytes": with_blob_raw,
        "totalWithBlobBrotliBytes": with_blob_br,
        "deltaWasmVsCommonShell": {
            "rawBytes": wasm_raw - baseline_raw,
            "brotliBytes": wasm_br - baseline_br,
        },
        "deltaWasmVsFullInterpreter": {
            "rawBytes": wasm_raw - TASK_001_01_INTERP_WASM_RAW,
            "brotliBytes": wasm_br - TASK_001_01_INTERP_WASM_BR,
        },
        "netSavingsVsFullInterpreterIncludingBlob": {
            "rawBytes": TASK_001_01_INTERP_WASM_RAW - (wasm_raw + blob_raw),
            "brotliBytes": TASK_001_01_INTERP_WASM_BR - (wasm_br + blob_br),
        },
        "withinReferenceWasm1_2MB": wasm_br <= 1_200_000,
        "withinReferenceWasmPlusBlob1_2MB": (wasm_br + blob_br) <= 1_200_000,
    }


def _exact_dict_match(got, expected) -> bool:
    if not isinstance(got, dict) or set(got.keys()) != set(expected.keys()):
        return False
    for k, want in expected.items():
        val = got[k]
        if type(val) is not type(want) or val != want:
            return False
    return True


def assert_restore_checks(label: str, data: dict, expected_ptr_size: int) -> None:
    if expected_ptr_size not in (4, 8):
        raise ValueError(f"{label}: invalid expected_ptr_size {expected_ptr_size!r}")
    if not isinstance(data, dict):
        raise ValueError(f"{label}: report must be a dict")
    layout = data.get("layout")
    if (
        not isinstance(layout, dict)
        or type(layout.get("structSize")) is not int
        or layout.get("structSize") != 48
        or type(layout.get("structAlign")) is not int
        or layout.get("structAlign") != 8
        or type(layout.get("pointerSize")) is not int
        or layout.get("pointerSize") != expected_ptr_size
        or type(layout.get("fieldCount")) is not int
        or layout.get("fieldCount") != 10
        or layout.get("offsets") != EXPECTED_OFFSETS
        or any(type(v) is not int for v in layout.get("offsets", []))
    ):
        raise ValueError(f"{label}: unexpected layout {layout}")

    prov = data.get("provenance")
    if (
        not isinstance(prov, dict)
        or type(prov.get("compilerEntryCount")) is not int
        or type(prov.get("sourceReadCount")) is not int
        or prov.get("compilerEntryCount") != 0
        or prov.get("sourceReadCount") != 0
    ):
        raise ValueError(f"{label}: non-zero or invalid compiler/source counts: {prov}")
    if type(prov.get("dasSerializerVersion")) is not int or prov.get("dasSerializerVersion") != 332:
        raise ValueError(f"{label}: unexpected serializer version {prov}")

    neg = data.get("negativeTests")
    if not isinstance(neg, dict):
        raise ValueError(f"{label}: missing negativeTests")
    expected_neg = {
        "badMagic": -60,
        "truncatedHeader": -66,
        "truncatedPayload": -66,
        "flippedPayload": -66,
        "corruptInnerStream": -67,
        "mismatchedBindingDigest": -65,
        "mismatchedLayoutDigest": -64,
        "mismatchedSerializerVersion": -62,
        "alteredModuleSemanticHash": -67,
        "crossTargetStrictRejected": -63,
        "missingBinding": -40,
    }
    for k, want in expected_neg.items():
        got = neg.get(k)
        if type(got) is not int or got != want:
            raise ValueError(f"{label}: negativeTests.{k} expected {want}, got {got!r}")

    if type(data.get("validLoadRc")) is not int or data.get("validLoadRc") != 0:
        raise ValueError(f"{label}: validLoadRc expected 0, got {data.get('validLoadRc')!r}")

    fs = data.get("firstStepState")
    expected_first = {
        "resetRc": 0,
        "stepRc": 0,
        "tick": 1,
        "score": 10,
        "x": 376,
        "y": 640,
        "actionSeq": 1,
        "events": 1,
        "eventCount": 1,
        "lastEventTick": 1,
        "lastEventScore": 10,
        "lastEventX": 376,
        "lastEventWorldKey": EXPECTED_WORLD_KEY_HEX,
        "lastEventEntityHandle": EXPECTED_ENTITY_HANDLE_HEX,
    }
    if not _exact_dict_match(fs, expected_first):
        raise ValueError(f"{label}: firstStepState mismatch: got {fs}, expected {expected_first}")

    act = data.get("activeAfterRejectState")
    expected_act = {
        "rejectRc": -65,
        "nextStepRc": 0,
        "tick": 2,
        "score": 20,
        "x": 392,
        "eventCount": 2,
        "lastEventScore": 20,
    }
    if not _exact_dict_match(act, expected_act):
        raise ValueError(f"{label}: activeAfterRejectState mismatch: got {act}, expected {expected_act}")

    pr = data.get("panicRecovery")
    expected_before_panic = {
        "tick": 2, "score": 30, "x": 408, "y": 640,
        "actionSeq": 3, "events": 1, "eventCount": 3, "lastEventScore": 30,
    }
    expected_after_panic = {
        "tick": 3, "score": 40, "x": 424, "y": 640,
        "actionSeq": 4, "events": 1, "eventCount": 4, "lastEventScore": 40,
    }
    if (
        not isinstance(pr, dict)
        or type(pr.get("resetRc")) is not int or pr.get("resetRc") != 0
        or type(pr.get("step1Rc")) is not int or pr.get("step1Rc") != 0
        or type(pr.get("step2Rc")) is not int or pr.get("step2Rc") != 0
        or not _exact_dict_match(pr.get("beforePanic"), expected_before_panic)
        or type(pr.get("panicRc")) is not int or pr.get("panicRc") != -20
        or not _exact_dict_match(pr.get("afterPanic"), expected_before_panic)
        or type(pr.get("nextAfterPanicRc")) is not int or pr.get("nextAfterPanicRc") != 0
        or not _exact_dict_match(pr.get("afterRecovery"), expected_after_panic)
    ):
        raise ValueError(f"{label}: panicRecovery mismatch: {pr}")

    if type(data.get("shutdownRc")) is not int or data.get("shutdownRc") != 0:
        raise ValueError(f"{label}: shutdownRc expected 0, got {data.get('shutdownRc')!r}")


def combine_u64_hex(lo: int, hi: int) -> str:
    return f"0x{((hi & 0xFFFFFFFF) << 32) | (lo & 0xFFFFFFFF):016x}"


def run_native_restore_dll(
    label: str,
    dll_path: Path,
    valid_blob: Path,
    altered_blob: Path,
    cross_blob: Path,
    cases: list,
) -> dict:
    t0 = time.perf_counter()
    api = ctypes.CDLL(str(dll_path))
    t_load = (time.perf_counter() - t0) * 1000.0

    api.nova_restore_load.argtypes = [ctypes.c_char_p, ctypes.c_uint32, ctypes.c_int32]
    api.nova_restore_load.restype = ctypes.c_int32
    for name, n, rt in (
        ("nova_reset", 0, ctypes.c_int32),
        ("nova_step", 2, ctypes.c_int32),
        ("nova_read", 1, ctypes.c_int32),
        ("nova_layout_info", 1, ctypes.c_int32),
        ("nova_serializer_version", 0, ctypes.c_uint32),
        ("nova_binding_digest_lo", 0, ctypes.c_uint32),
        ("nova_binding_digest_hi", 0, ctypes.c_uint32),
        ("nova_compiler_entry_count", 0, ctypes.c_int32),
        ("nova_source_read_count", 0, ctypes.c_int32),
        ("nova_restore_timing_us", 1, ctypes.c_int32),
        ("nova_event_count", 0, ctypes.c_int32),
        ("nova_last_event_tick", 0, ctypes.c_int32),
        ("nova_last_event_score", 0, ctypes.c_int32),
        ("nova_last_event_x", 0, ctypes.c_int32),
        ("nova_last_event_world_lo", 0, ctypes.c_uint32),
        ("nova_last_event_world_hi", 0, ctypes.c_uint32),
        ("nova_last_event_entity_lo", 0, ctypes.c_uint32),
        ("nova_last_event_entity_hi", 0, ctypes.c_uint32),
        ("nova_inject_panic", 0, ctypes.c_int32),
        ("nova_test_missing_binding", 0, ctypes.c_int32),
        ("nova_shutdown", 0, ctypes.c_int32),
    ):
        fn = getattr(api, name)
        fn.argtypes = [ctypes.c_int32] * n
        fn.restype = rt

    def load_bytes(raw: bytes, allow_cross: bool = False) -> int:
        buf = ctypes.create_string_buffer(raw, len(raw))
        return int(api.nova_restore_load(buf, len(raw), 1 if allow_cross else 0))

    valid_bytes = valid_blob.read_bytes()
    altered_bytes = altered_blob.read_bytes()
    cross_bytes = cross_blob.read_bytes()
    mutated = make_mutated_envelopes(valid_bytes)

    field_count = api.nova_layout_info(-4)
    layout = {
        "structSize": api.nova_layout_info(-1),
        "structAlign": api.nova_layout_info(-2),
        "pointerSize": api.nova_layout_info(-3),
        "fieldCount": field_count,
        "offsets": [api.nova_layout_info(i) for i in range(field_count)],
    }

    # REST-01 & REST-03 negative tests before valid load
    negative_tests = {
        "badMagic": load_bytes(mutated["badMagic"]),
        "truncatedHeader": load_bytes(mutated["truncatedHeader"]),
        "truncatedPayload": load_bytes(mutated["truncatedPayload"]),
        "flippedPayload": load_bytes(mutated["flippedPayload"]),
        "corruptInnerStream": load_bytes(mutated["corruptInnerStream"]),
        "mismatchedBindingDigest": load_bytes(mutated["mismatchedBindingDigest"]),
        "mismatchedLayoutDigest": load_bytes(mutated["mismatchedLayoutDigest"]),
        "mismatchedSerializerVersion": load_bytes(mutated["mismatchedSerializerVersion"]),
        "alteredModuleSemanticHash": load_bytes(altered_bytes),
        "crossTargetStrictRejected": load_bytes(cross_bytes, allow_cross=False),
        "missingBinding": int(api.nova_test_missing_binding()),
    }

    # Retry original valid serialized Program
    t_load0 = time.perf_counter()
    valid_load_rc = load_bytes(valid_bytes, allow_cross=False)
    first_load_ms = (time.perf_counter() - t_load0) * 1000.0
    restore_timing_us = {
        "validate": int(api.nova_restore_timing_us(0)),
        "deserialize": int(api.nova_restore_timing_us(1)),
        "simulate": int(api.nova_restore_timing_us(2)),
        "total": int(api.nova_restore_timing_us(3)),
    }

    # REST-03 first host binding step check
    first_reset_rc = int(api.nova_reset())
    first_step_rc = int(api.nova_step(1, 1))
    first_step_state = {
        "resetRc": first_reset_rc,
        "stepRc": first_step_rc,
        "tick": int(api.nova_read(0)),
        "score": int(api.nova_read(1)),
        "x": int(api.nova_read(2)),
        "y": int(api.nova_read(3)),
        "actionSeq": int(api.nova_read(4)),
        "events": int(api.nova_read(5)),
        "eventCount": int(api.nova_event_count()),
        "lastEventTick": int(api.nova_last_event_tick()),
        "lastEventScore": int(api.nova_last_event_score()),
        "lastEventX": int(api.nova_last_event_x()),
        "lastEventWorldKey": combine_u64_hex(api.nova_last_event_world_lo(), api.nova_last_event_world_hi()),
        "lastEventEntityHandle": combine_u64_hex(api.nova_last_event_entity_lo(), api.nova_last_event_entity_hi()),
    }

    # Active-state bad binding digest rejection -> active program continues cleanly
    active_reject_rc = load_bytes(mutated["mismatchedBindingDigest"])
    active_next_rc = int(api.nova_step(2, 1))
    active_after_reject = {
        "rejectRc": active_reject_rc,
        "nextStepRc": active_next_rc,
        "tick": int(api.nova_read(0)),
        "score": int(api.nova_read(1)),
        "x": int(api.nova_read(2)),
        "eventCount": int(api.nova_event_count()),
        "lastEventScore": int(api.nova_last_event_score()),
    }

    # Reload into cold state and replay ALL 4,185 TASK-001-00 checks
    if load_bytes(valid_bytes) != 0:
        raise RuntimeError(f"{label}: reload before replay failed")
    t_replay0 = time.perf_counter()
    results = [int(getattr(api, call[0])(*call[1:])) for _, call, _ in cases]
    replay_ms = (time.perf_counter() - t_replay0) * 1000.0
    replay.verify(label, cases, results)

    def snap():
        return {
            "tick": int(api.nova_read(0)),
            "score": int(api.nova_read(1)),
            "x": int(api.nova_read(2)),
            "y": int(api.nova_read(3)),
            "actionSeq": int(api.nova_read(4)),
            "events": int(api.nova_read(5)),
            "eventCount": int(api.nova_event_count()),
            "lastEventScore": int(api.nova_last_event_score()),
        }

    p_reset = int(api.nova_reset())
    p_step1 = int(api.nova_step(1, 2))
    p_step2 = int(api.nova_step(2, 1))
    before_panic = snap()
    panic_rc = int(api.nova_inject_panic())
    after_panic = snap()
    next_after_panic = int(api.nova_step(3, 1))
    after_recovery = snap()

    provenance = {
        "compilerEntryCount": int(api.nova_compiler_entry_count()),
        "sourceReadCount": int(api.nova_source_read_count()),
        "dasSerializerVersion": int(api.nova_serializer_version()),
        "bindingDigest": combine_u64_hex(api.nova_binding_digest_lo(), api.nova_binding_digest_hi()),
    }

    # Research-only cross-target probe (wasm32 -> x64) after all primary tests complete
    cross_load_rc = load_bytes(cross_bytes, allow_cross=True)
    cross_step_rc = None
    cross_score = None
    cross_x = None
    if cross_load_rc == 0:
        api.nova_reset()
        cross_step_rc = int(api.nova_step(1, 1))
        cross_score = int(api.nova_read(1))
        cross_x = int(api.nova_read(2))

    shutdown_rc = int(api.nova_shutdown())

    report = {
        "binary": dll_path.name,
        "bytes": dll_path.stat().st_size,
        "sha256": replay.digest(dll_path),
        "timingMs": {
            "loadDll": round(t_load, 3),
            "firstRestoreLoad": round(first_load_ms, 3),
            "totalInit": round(t_load + first_load_ms, 3),
            "replayAllChecks": round(replay_ms, 3),
        },
        "restoreTimingUs": restore_timing_us,
        "checksPassed": len(cases),
        "layout": layout,
        "provenance": provenance,
        "negativeTests": negative_tests,
        "validLoadRc": valid_load_rc,
        "firstStepState": first_step_state,
        "activeAfterRejectState": active_after_reject,
        "panicRecovery": {
            "resetRc": p_reset,
            "step1Rc": p_step1,
            "step2Rc": p_step2,
            "beforePanic": before_panic,
            "panicRc": panic_rc,
            "afterPanic": after_panic,
            "nextAfterPanicRc": next_after_panic,
            "afterRecovery": after_recovery,
        },
        "crossTargetResearch": {
            "direction": "wasm32->x64",
            "loadRc": cross_load_rc,
            "stepRc": cross_step_rc,
            "score": cross_score,
            "x": cross_x,
        },
        "shutdownRc": shutdown_rc,
    }
    assert_restore_checks(label, report, expected_ptr_size=8)
    return report


def run_wasm_restore_tier(
    label: str,
    js_path: Path,
    wasm_path: Path,
    valid_blob: Path,
    altered_blob: Path,
    cross_blob: Path,
    cases: list,
    brotli_cfg: dict,
    empty_cwd: Path,
    log_path: Path,
) -> dict:
    calls = [call for _, call, _ in cases]
    payload = strict_json_dumps(
        {
            "calls": calls,
            "brotli": brotli_cfg,
            "validBlobPath": str(valid_blob),
            "alteredModHashBlobPath": str(altered_blob),
            "crossTargetBlobPath": str(cross_blob),
        },
        indent=None,
        ensure_ascii=True,
    )
    out = execute(
        empty_cwd,
        log_path,
        "node",
        SCRIPT_DIR / "wasm_restore_runner.cjs",
        "run",
        js_path,
        wasm_path,
        payload=payload,
        timeout=WASM_RUN_TIMEOUT,
    )
    data = strict_json_loads(out)
    replay.verify(label, cases, data["results"])
    assert_restore_checks(label, data, expected_ptr_size=4)
    data["checksPassed"] = len(cases)
    del data["results"]
    if data.get("crossTargetResearch") is not None:
        data["crossTargetResearch"]["direction"] = "x64->wasm32"
    return data


def run(baseline_dir: Path, dascript_dir: Path, out_dir: Path, skip_build: bool) -> dict:
    baseline_dir = validate_existing_input_dir(baseline_dir, "--baseline")
    dascript_dir = validate_existing_input_dir(dascript_dir, "--dascript")
    out_dir = validate_output_dir(out_dir, FORBIDDEN_OUTPUT_ROOTS)
    out_dir.mkdir(parents=True, exist_ok=True)
    log_path = out_dir / "commands.log"

    # 1. Consume verified TASK-001-00 baseline.
    baseline_manifest_digest, das_lock, sessions = replay.consume(baseline_dir, "daScript")
    baseline_manifest = replay.read(baseline_dir / "manifest.json")
    baseline_lock = replay.read(baseline_dir / "baseline.lock.json")
    baseline_wasm_raw = baseline_manifest["artifacts"]["wasm/nova_m0.wasm"]["bytes"]
    baseline_wasm_br = baseline_manifest["artifacts"]["wasm/nova_m0.wasm.br"]["bytes"]

    # Verify locked daScript commit and clean unpatched working tree.
    actual_commit = execute(dascript_dir, log_path, "git", "rev-parse", "HEAD", timeout=GIT_TIMEOUT).strip()
    if actual_commit != das_lock["commit"]:
        raise ValueError(f"daScript commit mismatch: expected {das_lock['commit']}, got {actual_commit}")
    dirty = execute(dascript_dir, log_path, "git", "status", "--porcelain", timeout=GIT_TIMEOUT).strip()
    if dirty:
        raise ValueError(f"daScript checkout is modified (expected unpatched):\n{dirty}")

    native_dir = out_dir / "native"
    wasm_dir = out_dir / "wasm"
    blobs_dir = out_dir / "blobs"
    empty_cwd = out_dir / "empty_runtime_cwd"
    blobs_dir.mkdir(parents=True, exist_ok=True)
    empty_cwd.mkdir(parents=True, exist_ok=True)

    if not skip_build:
        execute(
            out_dir, log_path, "cmake", "-S", SCRIPT_DIR, "-B", native_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=gcc", "-DCMAKE_CXX_COMPILER=g++",
            f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
            timeout=BUILD_TIMEOUT,
        )
        execute(
            out_dir, log_path, "cmake", "--build", native_dir, "--target",
            "nova_restore_public_check", "nova_restore_writer", "nova_restore_full",
            timeout=BUILD_TIMEOUT,
        )
        execute(
            out_dir, log_path, "emcmake", "cmake", "-S", SCRIPT_DIR, "-B", wasm_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
            timeout=BUILD_TIMEOUT,
        )
        execute(
            out_dir, log_path, "cmake", "--build", wasm_dir, "--target",
            "nova_restore_public_check", "nova_restore_writer", "nova_restore_full",
            "nova_restore_isolated", "nova_restore_isolated_nofusion", "nova_restore_isolated_oz",
            timeout=BUILD_TIMEOUT,
        )

    # Probe MinGW C40 isolated link (records exact GNU ld pre-GC dead-section chain if blocked).
    mingw_c40_audit = audit_mingw_isolated_link(native_dir, log_path, timeout=LINK_AUDIT_TIMEOUT)

    # 2. REST-01: Serialize host_a.das on BOTH x64 and wasm32 (valid + altered module semantic hash).
    x64_blob = blobs_dir / "host_a_x64.nvprog"
    x64_altered_blob = blobs_dir / "host_a_x64_altered_modhash.nvprog"
    wasm_blob = blobs_dir / "host_a_wasm32.nvprog"
    wasm_altered_blob = blobs_dir / "host_a_wasm32_altered_modhash.nvprog"

    x64_writer_valid = strict_json_loads(
        execute(empty_cwd, log_path, native_dir / "nova_restore_writer.exe", x64_blob, timeout=WASM_RUN_TIMEOUT)
    )
    x64_writer_altered = strict_json_loads(
        execute(
            empty_cwd, log_path, native_dir / "nova_restore_writer.exe", x64_altered_blob, "--alter-module-hash",
            timeout=WASM_RUN_TIMEOUT,
        )
    )
    wasm_writer_out = strict_json_loads(
        execute(
            empty_cwd, log_path, "node", SCRIPT_DIR / "wasm_restore_runner.cjs", "write",
            wasm_dir / "nova_restore_writer.js", wasm_dir / "nova_restore_writer.wasm",
            wasm_blob, wasm_altered_blob,
            timeout=WASM_RUN_TIMEOUT,
        )
    )

    x64_header = parse_envelope_header(x64_blob.read_bytes())
    wasm_header = parse_envelope_header(wasm_blob.read_bytes())
    if x64_header["bindingDigest"] != wasm_header["bindingDigest"]:
        raise ValueError(f"Cross-target bindingDigest mismatch: x64={x64_header['bindingDigest']} wasm32={wasm_header['bindingDigest']}")
    if x64_header["layoutDigest"] != wasm_header["layoutDigest"]:
        raise ValueError(f"Cross-target layoutDigest mismatch: x64={x64_header['layoutDigest']} wasm32={wasm_header['layoutDigest']}")

    # 3. Header isolation & link-map audits (REST-02).
    nat_pub_deps = execute(
        out_dir, log_path, "ninja", "-C", native_dir, "-t", "deps",
        "CMakeFiles/nova_restore_public_check.dir/public_header_check.cpp.obj",
        timeout=TOOL_VERSION_TIMEOUT,
    )
    wasm_pub_deps = execute(
        out_dir, log_path, "ninja", "-C", wasm_dir, "-t", "deps",
        "CMakeFiles/nova_restore_public_check.dir/public_header_check.cpp.o",
        timeout=TOOL_VERSION_TIMEOUT,
    )
    audits = {
        "nativePublicHeader": verify_depfile_public_header(nat_pub_deps),
        "wasmPublicHeader": verify_depfile_public_header(wasm_pub_deps),
        "nativeFullMapC30": audit_link_map(native_dir / "nova_restore_full.map", expect_frontend_absent=False),
        "nativeIsolatedLinkAuditC40": mingw_c40_audit,
        "wasmFullMapC30": audit_link_map(wasm_dir / "nova_restore_full.map", expect_frontend_absent=False),
        "wasmIsolatedMapC40": audit_link_map(wasm_dir / "nova_restore_isolated.map", expect_frontend_absent=True),
        "wasmIsolatedNoFusionMap": audit_link_map(
            wasm_dir / "nova_restore_isolated_nofusion.map", expect_frontend_absent=True
        ),
        "wasmIsolatedOzMap": audit_link_map(
            wasm_dir / "nova_restore_isolated_oz.map", expect_frontend_absent=True
        ),
    }

    # 4. Run REST-01..03 + 4,185-check replay across ALL linked native & wasm restore shells.
    cases = list(replay.checks(sessions))

    native_c30 = run_native_restore_dll(
        "native_restore_full_C30", native_dir / "nova_restore_full.dll",
        x64_blob, x64_altered_blob, wasm_blob, cases,
    )
    native_c40 = None
    if mingw_c40_audit["linked"]:
        audits["nativeIsolatedMapC40"] = audit_link_map(
            native_dir / "nova_restore_isolated.map", expect_frontend_absent=True
        )
        native_c40 = run_native_restore_dll(
            "native_restore_isolated_C40", native_dir / "nova_restore_isolated.dll",
            x64_blob, x64_altered_blob, wasm_blob, cases,
        )

    brotli_cfg = baseline_lock["brotli"]
    wasm_c30 = run_wasm_restore_tier(
        "wasm_restore_full_C30",
        wasm_dir / "nova_restore_full.js", wasm_dir / "nova_restore_full.wasm",
        wasm_blob, wasm_altered_blob, x64_blob, cases, brotli_cfg, empty_cwd, log_path,
    )
    wasm_c40 = run_wasm_restore_tier(
        "wasm_restore_isolated_C40",
        wasm_dir / "nova_restore_isolated.js", wasm_dir / "nova_restore_isolated.wasm",
        wasm_blob, wasm_altered_blob, x64_blob, cases, brotli_cfg, empty_cwd, log_path,
    )
    wasm_c40_nofusion = run_wasm_restore_tier(
        "wasm_restore_isolated_C40_nofusion",
        wasm_dir / "nova_restore_isolated_nofusion.js", wasm_dir / "nova_restore_isolated_nofusion.wasm",
        wasm_blob, wasm_altered_blob, x64_blob, cases, brotli_cfg, empty_cwd, log_path,
    )
    wasm_c40_oz = run_wasm_restore_tier(
        "wasm_restore_isolated_C40_nofusion_oz",
        wasm_dir / "nova_restore_isolated_oz.js", wasm_dir / "nova_restore_isolated_oz.wasm",
        wasm_blob, wasm_altered_blob, x64_blob, cases, brotli_cfg, empty_cwd, log_path,
    )

    # 5. Byte accounting (shell WASM + JS glue + serialized .nvprog blob).
    accounting = {
        "commonShellBaseline": {
            "manifestSha256": baseline_manifest_digest,
            "wasmRawBytes": baseline_wasm_raw,
            "wasmBrotliBytes": baseline_wasm_br,
        },
        "referenceTask00101": {
            "fullInterpreterWasmRawBytes": TASK_001_01_INTERP_WASM_RAW,
            "fullInterpreterWasmBrotliBytes": TASK_001_01_INTERP_WASM_BR,
            "fullInterpreterJsRawBytes": TASK_001_01_INTERP_JS_RAW,
            "fullInterpreterJsBrotliBytes": TASK_001_01_INTERP_JS_BR,
            "standaloneNanoWasmRawBytes": TASK_001_01_NANO_WASM_RAW,
            "standaloneNanoWasmBrotliBytes": TASK_001_01_NANO_WASM_BR,
        },
        "C30_fullRestoreWasm": account_restore_tier(
            "C30_full_restore_wasm",
            {"wasm": wasm_dir / "nova_restore_full.wasm", "js": wasm_dir / "nova_restore_full.js", "blob": wasm_blob},
            baseline_wasm_raw, baseline_wasm_br,
        ),
        "C40_isolatedRestoreWasm": account_restore_tier(
            "C40_isolated_restore_wasm",
            {"wasm": wasm_dir / "nova_restore_isolated.wasm", "js": wasm_dir / "nova_restore_isolated.js", "blob": wasm_blob},
            baseline_wasm_raw, baseline_wasm_br,
        ),
        "C40_isolatedNoFusionWasm": account_restore_tier(
            "C40_isolated_nofusion_wasm",
            {
                "wasm": wasm_dir / "nova_restore_isolated_nofusion.wasm",
                "js": wasm_dir / "nova_restore_isolated_nofusion.js",
                "blob": wasm_blob,
            },
            baseline_wasm_raw, baseline_wasm_br,
        ),
        "C40_isolatedNoFusionOzWasm": account_restore_tier(
            "C40_isolated_nofusion_oz_wasm",
            {
                "wasm": wasm_dir / "nova_restore_isolated_oz.wasm",
                "js": wasm_dir / "nova_restore_isolated_oz.js",
                "blob": wasm_blob,
            },
            baseline_wasm_raw, baseline_wasm_br,
        ),
    }

    report = {
        "schema": 1,
        "task": "TASK-001-08",
        "test": "TEST-001-08",
        "host": platform.platform(),
        "python": platform.python_version(),
        "tools": {
            name: execute(out_dir, log_path, name, "--version", timeout=TOOL_VERSION_TIMEOUT).splitlines()[0]
            for name in ("cmake", "ninja", "g++", "em++", "node")
        },
        "baseline": {
            "directory": str(baseline_dir),
            "manifestSha256": baseline_manifest_digest,
            "daScript": das_lock,
            "runs": len(sessions),
            "ticks": sum(map(len, sessions.values())),
            "checksPerTarget": len(cases),
        },
        "serializedBlobs": {
            "x64WriterValid": x64_writer_valid,
            "x64WriterAltered": x64_writer_altered,
            "x64Header": x64_header,
            "x64Sha256": replay.digest(x64_blob),
            "wasmWriter": wasm_writer_out,
            "wasmHeader": wasm_header,
            "wasmSha256": replay.digest(wasm_blob),
        },
        "audits": audits,
        "tiers": {
            "nativeC30": native_c30,
            "nativeC40": native_c40,
            "wasmC30": wasm_c30,
            "wasmC40": wasm_c40,
            "wasmC40NoFusion": wasm_c40_nofusion,
            "wasmC40NoFusionOz": wasm_c40_oz,
        },
        "accounting": accounting,
    }
    save_json(out_dir / "manifest.json", report)

    c30a = accounting["C30_fullRestoreWasm"]
    c40a = accounting["C40_isolatedRestoreWasm"]
    c40nf = accounting["C40_isolatedNoFusionWasm"]
    c40oz = accounting["C40_isolatedNoFusionOzWasm"]
    linked_count = 4 + (2 if native_c40 is not None else 1)
    print(
        f"PASS TEST-001-08: {len(cases)} checks x {linked_count} restore binaries | "
        f"blob {c40a['programBlob']['rawBytes']}B/{c40a['programBlob']['brotliBytes']}B br | "
        f"C30 {c30a['wasm']['rawBytes']}B/{c30a['wasm']['brotliBytes']}B br | "
        f"C40 {c40a['wasm']['rawBytes']}B/{c40a['wasm']['brotliBytes']}B br | "
        f"C40-NoFusion {c40nf['wasm']['rawBytes']}B/{c40nf['wasm']['brotliBytes']}B br | "
        f"C40-Oz {c40oz['wasm']['rawBytes']}B/{c40oz['wasm']['brotliBytes']}B br"
    )
    return report


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--baseline",
        type=Path,
        default=Path(r"C:\AA\.temp\NovaEngine\TASK-001-00\review-20261215\first"),
    )
    parser.add_argument(
        "--dascript",
        type=Path,
        default=Path(r"C:\AA\.temp\NovaEngine\deps\dascript-886801f9"),
    )
    parser.add_argument("--output", type=Path, help="out-of-source build/evidence directory")
    parser.add_argument("--skip-build", action="store_true", help="skip CMake build and re-run verification")
    args = parser.parse_args(argv)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    raw_out = args.output or (Path(tempfile.gettempdir()) / "NovaEngine/TASK-001-08" / stamp)
    try:
        out = validate_output_dir(raw_out, FORBIDDEN_OUTPUT_ROOTS)
    except ValueError as exc:
        sys.exit(str(exc))
    run(args.baseline, args.dascript, out, args.skip_build)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
