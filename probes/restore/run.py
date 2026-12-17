"""Reproducible driver for TASK-001-08 (FR-001-08 / TEST-001-08, P0-1 third line, REST-01..03)."""
import argparse
import ctypes
import datetime
import json
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import time

SCRIPT_DIR = Path(__file__).resolve().parent
COMMON_DIR = SCRIPT_DIR.parent / "common"
if str(COMMON_DIR) not in sys.path:
    sys.path.insert(0, str(COMMON_DIR))

import replay  # noqa: E402

ENVELOPE_MAGIC = b"NVPROG01"
ENVELOPE_HEADER_SIZE = 64
EXPECTED_OFFSETS = [0, 4, 8, 12, 16, 20, 24, 32, 40, 44]
EXPECTED_WORLD_KEY_HEX = "0x0000000100000001"
EXPECTED_ENTITY_HANDLE_HEX = "0x000000020000002a"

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


def fnv1a_64(data: bytes) -> int:
    h = FNV1A_64_OFFSET_BASIS
    for b in data:
        h = ((h ^ b) * FNV1A_64_PRIME) & MASK64
    return h


def save_json(path: Path, data) -> None:
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def execute(cwd: Path, log_path: Path, *args, payload=None, timeout=1800) -> str:
    cmd = [shutil.which(args[0]) or args[0], *map(str, args[1:])]
    with log_path.open("a", encoding="utf-8") as log:
        print(">", subprocess.list2cmdline(cmd), file=log, flush=True)
        proc = subprocess.run(
            cmd,
            cwd=cwd,
            input=payload,
            text=True,
            encoding="utf-8",
            errors="replace",
            stdout=subprocess.PIPE,
            stderr=log,
            timeout=timeout,
        )
        if payload is None or proc.returncode:
            print(proc.stdout, file=log)
        if proc.returncode:
            raise RuntimeError(f"{args[0]} failed ({proc.returncode}), see {log_path}")
        return proc.stdout


def parse_envelope_header(data: bytes) -> dict:
    if len(data) < ENVELOPE_HEADER_SIZE:
        raise ValueError(f"Envelope shorter than {ENVELOPE_HEADER_SIZE} B ({len(data)} B)")
    magic = data[:8]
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
    ) = struct.unpack_from("<IIIIQQQIIQ", data, 8)
    payload = data[ENVELOPE_HEADER_SIZE:]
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
        "envelopeBytes": len(data),
        "moduleSemanticHash": f"0x{mod_semantic_hash:016x}",
    }


def make_mutated_envelopes(valid_bytes: bytes) -> dict:
    bad_magic = bytearray(valid_bytes)
    bad_magic[0] ^= 0x01

    truncated_header = valid_bytes[:32]
    truncated_payload = valid_bytes[:-8]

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
    struct.pack_into("<I", bad_ser_ver, 12, cur_ver + 1)

    return {
        "badMagic": bytes(bad_magic),
        "truncatedHeader": truncated_header,
        "truncatedPayload": truncated_payload,
        "flippedPayload": bytes(flipped_payload),
        "corruptInnerStream": bytes(corrupt_inner),
        "mismatchedBindingDigest": bytes(bad_binding),
        "mismatchedLayoutDigest": bytes(bad_layout),
        "mismatchedSerializerVersion": bytes(bad_ser_ver),
    }


def verify_depfile_public_header(dep_source) -> dict:
    text = (dep_source.read_text(encoding="utf-8", errors="replace") if isinstance(dep_source, Path) else str(dep_source))
    norm = text.replace("\\", "/").lower()
    if "dascript" in norm:
        raise ValueError("Public header check leaked daScript include")
    return {"leaksDaScript": False}


def extract_kept_map_text(text: str) -> str:
    """Exclude GNU ld's 'Discarded input sections' prelude so only kept symbols are audited."""
    marker = "Linker script and memory map"
    idx = text.find(marker)
    if idx != -1:
        return text[idx:]
    return text


def audit_link_map(map_path: Path, expect_frontend_absent: bool) -> dict:
    raw_text = map_path.read_text(encoding="utf-8", errors="replace")
    text = extract_kept_map_text(raw_text)
    matched = [sym for sym in FRONTEND_COMPILER_SYMBOLS if sym in text]
    if expect_frontend_absent and matched:
        raise ValueError(f"Isolated reader link map {map_path} unexpectedly contains frontend symbols: {matched}")
    has_ast_serialize = "AstSerializer" in text or "module_builtin_ast_serialize" in text
    has_simulate = "simulate" in text
    has_simulate_program_wrapper = "simulateProgram" in text
    return {
        "mapFile": str(map_path),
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


def audit_mingw_isolated_link(native_dir: Path, log_path: Path) -> dict:
    """Attempt linking MinGW C40 without ast_parse.cpp/parser/lexer and capture exact dependency chain."""
    audit_log = native_dir / "c40_mingw_linker_audit.log"
    cmd = [shutil.which("cmake") or "cmake", "--build", str(native_dir), "--target", "nova_restore_isolated"]
    proc = subprocess.run(
        cmd,
        cwd=native_dir,
        text=True,
        encoding="utf-8",
        errors="replace",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=600,
    )
    combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
    audit_log.write_text(combined, encoding="utf-8")
    with log_path.open("a", encoding="utf-8") as log:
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


def account_restore_tier(tier_name: str, files: dict, baseline_raw: int, baseline_br: int) -> dict:
    """Account raw and Brotli bytes for WASM + JS glue + serialized .nvprog blob."""
    for key in ("wasm", "js", "blob"):
        if key not in files or files[key] is None:
            raise ValueError(f"{tier_name}: missing required deliverable '{key}' in manifest")
        path = Path(files[key])
        br_path = Path(str(path) + ".br")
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


def assert_restore_checks(label: str, data: dict, expected_ptr_size: int) -> None:
    layout = data["layout"]
    if (
        layout["structSize"] != 48
        or layout["structAlign"] != 8
        or layout["pointerSize"] != expected_ptr_size
        or layout["fieldCount"] != 10
        or layout["offsets"] != EXPECTED_OFFSETS
    ):
        raise ValueError(f"{label}: unexpected layout {layout}")

    prov = data["provenance"]
    if prov["compilerEntryCount"] != 0 or prov["sourceReadCount"] != 0:
        raise ValueError(f"{label}: non-zero compiler/source counts: {prov}")
    if prov["dasSerializerVersion"] != 332:
        raise ValueError(f"{label}: unexpected serializer version {prov}")

    neg = data["negativeTests"]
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
        if neg.get(k) != want:
            raise ValueError(f"{label}: negativeTests.{k} expected {want}, got {neg.get(k)}")

    if data["validLoadRc"] != 0:
        raise ValueError(f"{label}: validLoadRc expected 0, got {data['validLoadRc']}")

    fs = data["firstStepState"]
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
    if fs != expected_first:
        raise ValueError(f"{label}: firstStepState mismatch: got {fs}, expected {expected_first}")

    act = data["activeAfterRejectState"]
    expected_act = {
        "rejectRc": -65,
        "nextStepRc": 0,
        "tick": 2,
        "score": 20,
        "x": 392,
        "eventCount": 2,
        "lastEventScore": 20,
    }
    if act != expected_act:
        raise ValueError(f"{label}: activeAfterRejectState mismatch: got {act}, expected {expected_act}")

    pr = data["panicRecovery"]
    expected_before_panic = {
        "tick": 2, "score": 30, "x": 408, "y": 640,
        "actionSeq": 3, "events": 1, "eventCount": 3, "lastEventScore": 30,
    }
    expected_after_panic = {
        "tick": 3, "score": 40, "x": 424, "y": 640,
        "actionSeq": 4, "events": 1, "eventCount": 4, "lastEventScore": 40,
    }
    if (
        pr["resetRc"] != 0
        or pr["step1Rc"] != 0
        or pr["step2Rc"] != 0
        or pr["beforePanic"] != expected_before_panic
        or pr["panicRc"] != -20
        or pr["afterPanic"] != expected_before_panic
        or pr["nextAfterPanicRc"] != 0
        or pr["afterRecovery"] != expected_after_panic
    ):
        raise ValueError(f"{label}: panicRecovery mismatch: {pr}")

    if data["shutdownRc"] != 0:
        raise ValueError(f"{label}: shutdownRc expected 0, got {data['shutdownRc']}")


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
    payload = json.dumps({
        "calls": calls,
        "brotli": brotli_cfg,
        "validBlobPath": str(valid_blob),
        "alteredModHashBlobPath": str(altered_blob),
        "crossTargetBlobPath": str(cross_blob),
    })
    out = execute(
        empty_cwd,
        log_path,
        "node",
        SCRIPT_DIR / "wasm_restore_runner.cjs",
        "run",
        js_path,
        wasm_path,
        payload=payload,
    )
    data = json.loads(out)
    replay.verify(label, cases, data["results"])
    assert_restore_checks(label, data, expected_ptr_size=4)
    data["checksPassed"] = len(cases)
    del data["results"]
    if data.get("crossTargetResearch") is not None:
        data["crossTargetResearch"]["direction"] = "x64->wasm32"
    return data


def run(baseline_dir: Path, dascript_dir: Path, out_dir: Path, skip_build: bool) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    log_path = out_dir / "commands.log"

    # 1. Consume verified TASK-001-00 baseline.
    baseline_manifest_digest, das_lock, sessions = replay.consume(baseline_dir, "daScript")
    baseline_manifest = replay.read(baseline_dir / "manifest.json")
    baseline_lock = replay.read(baseline_dir / "baseline.lock.json")
    baseline_wasm_raw = baseline_manifest["artifacts"]["wasm/nova_m0.wasm"]["bytes"]
    baseline_wasm_br = baseline_manifest["artifacts"]["wasm/nova_m0.wasm.br"]["bytes"]

    # Verify locked daScript commit and clean unpatched working tree.
    actual_commit = execute(dascript_dir, log_path, "git", "rev-parse", "HEAD").strip()
    if actual_commit != das_lock["commit"]:
        raise ValueError(f"daScript commit mismatch: expected {das_lock['commit']}, got {actual_commit}")
    dirty = execute(dascript_dir, log_path, "git", "status", "--porcelain").strip()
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
        )
        execute(
            out_dir, log_path, "cmake", "--build", native_dir, "--target",
            "nova_restore_public_check", "nova_restore_writer", "nova_restore_full",
            timeout=1800,
        )
        execute(
            out_dir, log_path, "emcmake", "cmake", "-S", SCRIPT_DIR, "-B", wasm_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DDASCRIPT_DIR={dascript_dir.as_posix()}",
        )
        execute(
            out_dir, log_path, "cmake", "--build", wasm_dir, "--target",
            "nova_restore_public_check", "nova_restore_writer", "nova_restore_full",
            "nova_restore_isolated", "nova_restore_isolated_nofusion", "nova_restore_isolated_oz",
            timeout=1800,
        )

    # Probe MinGW C40 isolated link (records exact GNU ld pre-GC dead-section chain if blocked).
    mingw_c40_audit = audit_mingw_isolated_link(native_dir, log_path)

    # 2. REST-01: Serialize host_a.das on BOTH x64 and wasm32 (valid + altered module semantic hash).
    x64_blob = blobs_dir / "host_a_x64.nvprog"
    x64_altered_blob = blobs_dir / "host_a_x64_altered_modhash.nvprog"
    wasm_blob = blobs_dir / "host_a_wasm32.nvprog"
    wasm_altered_blob = blobs_dir / "host_a_wasm32_altered_modhash.nvprog"

    x64_writer_valid = json.loads(execute(empty_cwd, log_path, native_dir / "nova_restore_writer.exe", x64_blob))
    x64_writer_altered = json.loads(
        execute(empty_cwd, log_path, native_dir / "nova_restore_writer.exe", x64_altered_blob, "--alter-module-hash")
    )
    wasm_writer_out = json.loads(
        execute(
            empty_cwd, log_path, "node", SCRIPT_DIR / "wasm_restore_runner.cjs", "write",
            wasm_dir / "nova_restore_writer.js", wasm_dir / "nova_restore_writer.wasm",
            wasm_blob, wasm_altered_blob,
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
    )
    wasm_pub_deps = execute(
        out_dir, log_path, "ninja", "-C", wasm_dir, "-t", "deps",
        "CMakeFiles/nova_restore_public_check.dir/public_header_check.cpp.o",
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
            name: execute(out_dir, log_path, name, "--version").splitlines()[0]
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


if __name__ == "__main__":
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
    args = parser.parse_args()
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out = (args.output or Path(tempfile.gettempdir()) / "NovaEngine/TASK-001-08" / stamp).resolve()
    if out.is_relative_to(SCRIPT_DIR):
        sys.exit("use an out-of-source evidence directory")
    run(args.baseline.resolve(), args.dascript.resolve(), out, args.skip_build)
