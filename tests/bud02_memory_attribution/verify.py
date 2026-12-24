#!/usr/bin/env python3
"""SPEC-009 BUD-02 Same-Timeline Whole-Process Peak Memory Attribution Suite.

Verifies on the registered Headless Chrome + WebGL2 hosts (Emscripten wasm32, ANGLE D3D11,
RHI GPU tracking + WASM linear memory + JS Heap).

Checks:
  1. Strict ADR-0012 zero-STL source purity, header boundary trace (-H), and symbol scan (llvm-nm).
  2. 6-phase unified timeline (T0_Boot -> T1_EmptyScene -> T2_BundleALoaded ->
     T3_DualBundlePeak_AplusB -> T4_BundleARetired -> T5_Shutdown):
     - Managed CPU domains (Core/Scene/Render/UI/Asset/BundleA/BundleB/Staging) exact rollup &
       non-sum-of-peaks simultaneous peak proof.
     - Real GPU resource accounting (WebGL2 RHI tracked bytes + explicit null + unavailable_reason
       for driver-private VRAM and VMA).
     - Chrome WASM linear memory capacity & JS Heap; browser OS residency is explicit null.
     - Unmanaged WASM residual includes runtime overhead and unused linear memory.
       Third-party live allocations are unavailable without allocator counters.
  3. Negative Case 1 (Budget Exhaustion Protects Old Bundle A Playable):
     - Under tight Asset budget cap, Bundle B load fails OOM and rolls back with Staging == 0,
       BundleB == 0, zero GPU leaks; old Bundle A remains active, playable (SceneWorld step +
       RmlUi HUD click), and pixel-identical on real GPU; MemoryPressureController reclaims idle
       optional cache and retry under the SAME cap succeeds; exit clean (managedLive=0, gpuLive=0, leaks=0).
  4. Negative Case 2 (Missing Counter Never-Zero Guard):
     - Validates every unavailable hardware/OS/third-party metric is JSON null (never 0) with a
       non-empty unavailable_reason; runs fault-injection self-test proving 0 is rejected.
  5. WebGL2 capture parity (Bundle A vs OOM-recovered A == 0 diff, Bundle B vs retry B == 0 diff,
     Bundle A vs Bundle B visibly distinct) and repo gates (check_docs.py + scripts unittest).

Run from GameEngine root with Python 3.11+:
    python -B tests/bud02_memory_attribution/verify.py
"""
from __future__ import annotations

import argparse
import base64
import copy
import hashlib
import json
import math
import os
from pathlib import Path
import re
import runpy
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
from typing import TYPE_CHECKING
import zlib

sys.dont_write_bytecode = True

if TYPE_CHECKING:
    from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = BASE / "spec009_bud02"
RMLUI_DIR = Path(os.environ.get("RMLUI_SOURCE_DIR") or (BASE / "deps/rmlui-58c75153"))
CHROME = Path(os.environ.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe")

RHI = runpy.run_path(str(ROOT / "tests/rhi/verify.py"))

WIDTH = 256
HEIGHT = 256
CAPTURE_NAMES = ("bundle_a", "bundle_b", "neg_a_after_oom", "neg_b_after_retry")
EXPECTED_PHASES = (
    "T0_Boot",
    "T1_EmptyScene",
    "T2_BundleALoaded",
    "T3_DualBundlePeak_AplusB",
    "T4_BundleARetired",
    "T5_Shutdown",
)
EXPECTED_DOMAINS = ("Core", "Scene", "Render", "UI", "Asset", "BundleA", "BundleB", "Staging")

COMPILE_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
FORBIDDEN_STL_SRC = re.compile(
    r"\bstd::(?!move\()|__gnu_cxx|"
    r"#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)
FORBIDDEN_SHARED_HDR_TRACE = re.compile(
    r"[/\\](windows\.h|psapi\.h|vulkan\w*\.h|vk_mem_alloc\.h|gl\.h|gl3\.h|emscripten\.h|"
    r"RmlUi[/\\]|d3d\w+\.h|dxgi\.h|glfw3?\.h|SDL\w*\.h)[/\\\s]?",
    re.I,
)
STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<"
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


def _is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def validate_output_dir(raw_output: Path, repo_root: Path) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")

    abs_path = Path(os.path.abspath(text))
    if abs_path == abs_path.parent or not abs_path.name:
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if resolved == resolved.parent or not resolved.name:
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        if resolved.is_relative_to(root) or root.is_relative_to(resolved):
            raise ValueError(f"--output must be an out-of-tree directory outside {root}: {resolved}")

    return resolved


def _validate_timeout(timeout: int | float) -> int | float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _validate_cmd(cmd: list[str]) -> list[str]:
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess command argument: {item!r}")
    return cmd


def try_import_pillow():
    try:
        from PIL import Image, ImageChops

        return Image, ImageChops
    except ImportError:
        return None, None


def _png_chunk(tag: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(tag + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)


def encode_rgba_png(width: int, height: int, rgba: bytes) -> bytes:
    require(width > 0 and height > 0, f"invalid PNG dimensions: {width}x{height}")
    stride = width * 4
    require(len(rgba) == stride * height, f"RGBA size mismatch for PNG encode: {len(rgba)} != {stride * height}")
    scanlines = b"".join(b"\x00" + rgba[y * stride : (y + 1) * stride] for y in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", zlib.compress(scanlines, level=6)) + _png_chunk(b"IEND", b"")


def decode_rgba_png(data: bytes) -> tuple[int, int, bytes]:
    require(data.startswith(b"\x89PNG\r\n\x1a\n"), "invalid PNG signature")
    pos = 8
    width = 0
    height = 0
    saw_ihdr = False
    saw_iend = False
    idat_parts: list[bytes] = []
    while pos < len(data):
        require(pos + 12 <= len(data), "truncated PNG chunk header")
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        tag = data[pos + 4 : pos + 8]
        payload_start = pos + 8
        payload_end = payload_start + length
        require(payload_end + 4 <= len(data), f"truncated PNG chunk {tag!r}")
        payload = data[payload_start:payload_end]
        expected_crc = struct.unpack(">I", data[payload_end : payload_end + 4])[0]
        actual_crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        require(actual_crc == expected_crc, f"PNG CRC mismatch in chunk {tag!r}")
        pos = payload_end + 4
        if tag == b"IHDR":
            require(length == 13, f"invalid IHDR length: {length}")
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", payload)
            require(
                width > 0 and height > 0 and bit_depth == 8 and color_type == 6 and comp == 0 and filt == 0 and interlace == 0,
                f"unsupported PNG format in IHDR: {(width, height, bit_depth, color_type, comp, filt, interlace)}",
            )
            saw_ihdr = True
        elif tag == b"IDAT":
            idat_parts.append(payload)
        elif tag == b"IEND":
            require(length == 0, "non-empty IEND chunk")
            saw_iend = True
            break
    require(saw_ihdr and saw_iend and idat_parts, "incomplete PNG stream")
    raw_scanlines = zlib.decompress(b"".join(idat_parts))
    stride = width * 4
    require(len(raw_scanlines) == height * (stride + 1), "PNG decompressed scanline size mismatch")
    out = bytearray(height * stride)
    prev_row = bytes(stride)
    for y in range(height):
        row_offset = y * (stride + 1)
        ftype = raw_scanlines[row_offset]
        src = raw_scanlines[row_offset + 1 : row_offset + 1 + stride]
        cur = bytearray(stride)
        if ftype == 0:
            cur[:] = src
        elif ftype == 1:
            for i in range(stride):
                left = cur[i - 4] if i >= 4 else 0
                cur[i] = (src[i] + left) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                cur[i] = (src[i] + prev_row[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = cur[i - 4] if i >= 4 else 0
                cur[i] = (src[i] + ((left + prev_row[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                a = cur[i - 4] if i >= 4 else 0
                b = prev_row[i]
                c = prev_row[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (src[i] + pred) & 0xFF
        else:
            raise RuntimeError(f"unsupported PNG filter type: {ftype}")
        out[y * stride : (y + 1) * stride] = cur
        prev_row = bytes(cur)
    return width, height, bytes(out)


def difference_rgba(left: bytes, right: bytes, width: int = WIDTH, height: int = HEIGHT) -> dict[str, int]:
    expected = width * height * 4
    require(len(left) == expected and len(right) == expected,
            f"RGBA buffer size mismatch: {len(left)} vs {len(right)} (expected {expected})")
    if left == right:
        return {"maxChannel": 0, "pixels": 0}
    maximum = 0
    count = 0
    for i in range(0, expected, 4):
        r = abs(left[i] - right[i])
        g = abs(left[i + 1] - right[i + 1])
        b = abs(left[i + 2] - right[i + 2])
        a = abs(left[i + 3] - right[i + 3])
        if r or g or b or a:
            count += 1
            m = max(r, g, b, a)
            if m > maximum:
                maximum = m
    return {"maxChannel": maximum, "pixels": count}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def digest(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def save_json(path: Path, value: object) -> None:
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def check_stl_purity() -> list[str]:
    # Negative self-check of regex detector
    for bad in ("#include <vector>", "std::string x;", "std::unordered_map<int,int> m;"):
        require(FORBIDDEN_STL_SRC.search(bad) is not None, f"STL detector self-check missed: {bad}")

    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(sources) == 3, f"expected 3 own C++ sources, found {[s.name for s in sources]}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def check_optional_metric(container: dict, key: str, *, must_be_unavailable: bool, must_be_available: bool,
                          ctx: str) -> None:
    reason_key = f"{key}_unavailable_reason"
    require(key in container and reason_key in container, f"{ctx}: missing {key} or {reason_key}")
    val = container[key]
    reason = container[reason_key]

    if must_be_unavailable:
        require(val is None, f"{ctx}: unavailable metric '{key}' MUST be null (never 0!), got {val!r}")
        require(isinstance(reason, str) and len(reason.strip()) >= 8,
                f"{ctx}: unavailable metric '{key}' missing non-empty {reason_key}: {reason!r}")
    elif must_be_available:
        require(val is not None and isinstance(val, (int, float)) and not isinstance(val, bool) and math.isfinite(val),
                f"{ctx}: available metric '{key}' must be finite number, got {val!r}")
        require(reason is None, f"{ctx}: available metric '{key}' should have null {reason_key}, got {reason!r}")
    else:
        if val is None:
            require(isinstance(reason, str) and len(reason.strip()) >= 8,
                    f"{ctx}: null metric '{key}' missing non-empty {reason_key}: {reason!r}")
        else:
            require(type(val) is int or (isinstance(val, float) and math.isfinite(val)),
                    f"{ctx}: metric '{key}' must be finite number or null, got {val!r}")
            require(reason is None, f"{ctx}: non-null metric '{key}' must have null {reason_key}")


def validate_missing_counter_never_zero_rules(report: dict, backend: str = "webgl2") -> None:
    """Enforces the BUD-02 missing-counter-never-zero rule across every timeline sample."""
    require(backend == "webgl2", f"expected webgl2 backend, got {backend}")
    timeline = report.get("timeline", [])
    require(len(timeline) == 6, f"{backend}: expected 6 timeline samples, got {len(timeline)}")

    for idx, sample in enumerate(timeline):
        phase = sample["phase"]
        ctx = f"{backend}:{phase}"
        gpu = sample["gpu"]
        proc = sample["process"]
        attr = sample["attribution"]
        check_optional_metric(attr, "third_party_live_bytes", must_be_unavailable=True,
                              must_be_available=False, ctx=ctx)

        # Chrome WebGL2: driver-private VRAM, VMA, and OS process counters MUST be null (never 0!)
        check_optional_metric(proc, "working_set_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(proc, "private_usage_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(proc, "peak_working_set_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(proc, "wasm_linear_memory_bytes", must_be_unavailable=False, must_be_available=True, ctx=ctx)
        # The WebGL2 probe publishes each JS heap counter as a positive OptionalU64 or null.
        for key in ("js_heap_used_bytes", "js_heap_total_bytes", "js_heap_limit_bytes"):
            check_optional_metric(proc, key, must_be_unavailable=False, must_be_available=False, ctx=ctx)
            value = proc[key]
            if value is not None:
                require(isinstance(value, int) and 0 < value < (1 << 64),
                        f"{ctx}: {key} must be a positive uint64 when available, got {value!r}")

        check_optional_metric(gpu, "vma_allocation_count", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(gpu, "vma_memory_block_count", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(gpu, "vma_internal_aligned_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(gpu, "device_local_vram_usage_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(gpu, "device_local_vram_budget_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(gpu, "device_local_vram_capacity_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(gpu, "host_visible_heap_usage_bytes", must_be_unavailable=True, must_be_available=False, ctx=ctx)

        check_optional_metric(attr, "third_party_unmanaged_os_private_bytes", must_be_unavailable=True,
                              must_be_available=False, ctx=ctx)
        check_optional_metric(attr, "third_party_unmanaged_os_private_delta_from_t0_bytes",
                              must_be_unavailable=True, must_be_available=False, ctx=ctx)
        check_optional_metric(attr, "wasm_linear_memory_unmanaged_bytes", must_be_unavailable=False,
                              must_be_available=True, ctx=ctx)


def run_missing_counter_never_zero_self_test(gl_report: dict) -> dict:
    """Fault-injection self-test proving that filling 0 for any unavailable counter is REJECTED."""
    cases = [
        ("webgl2_vram_zero_rejected", gl_report, "webgl2", ("timeline", 3, "gpu", "device_local_vram_usage_bytes"), 0),
        ("webgl2_private_zero_rejected", gl_report, "webgl2", ("timeline", 3, "process", "private_usage_bytes"), 0),
        ("webgl2_working_set_zero_rejected", gl_report, "webgl2", ("timeline", 3, "process", "working_set_bytes"), 0),
        ("webgl2_vma_zero_rejected", gl_report, "webgl2", ("timeline", 3, "gpu", "vma_allocation_count"), 0),
        ("webgl2_vma_internal_zero_rejected", gl_report, "webgl2", ("timeline", 3, "gpu", "vma_internal_aligned_bytes"), 0),
        ("webgl2_missing_reason_rejected", gl_report, "webgl2", ("timeline", 3, "gpu", "device_local_vram_usage_bytes_unavailable_reason"), ""),
        ("webgl2_residual_as_live_rejected", gl_report, "webgl2", ("timeline", 3, "attribution", "third_party_live_bytes"),
         gl_report["timeline"][3]["attribution"]["wasm_linear_memory_unmanaged_bytes"]),
        ("webgl2_third_party_zero_rejected", gl_report, "webgl2", ("timeline", 3, "attribution", "third_party_live_bytes"), 0),
    ]
    results = {}
    for name, base_report, backend, path, bad_val in cases:
        mutated = copy.deepcopy(base_report)
        cur = mutated
        for key in path[:-1]:
            cur = cur[key]
        cur[path[-1]] = bad_val
        rejected = False
        err_msg = ""
        try:
            validate_missing_counter_never_zero_rules(mutated, backend)
        except RuntimeError as exc:
            rejected = True
            err_msg = str(exc)
        require(rejected, f"Missing-counter-never-zero self-test '{name}' FAILED to reject bad value {bad_val!r}")
        results[name] = {"rejected": True, "error": err_msg}
    return results


def validate_backend_report(report: dict, backend: str) -> dict:
    require(report.get("ok") is True and report.get("failures") == 0, f"{backend}: report failed: {report}")
    require(report.get("backend") == backend, f"unexpected backend {report.get('backend')} vs {backend}")

    validate_missing_counter_never_zero_rules(report, backend)

    tl = report["timeline"]
    require(tuple(s["phase"] for s in tl) == EXPECTED_PHASES,
            f"{backend}: phase mismatch {[s['phase'] for s in tl]}")

    prev_ts = -1.0
    for idx, s in enumerate(tl):
        require(s["sample_seq"] == idx, f"{backend}: sample_seq mismatch at {idx}")
        require(s["hierarchy_valid"] is True, f"{backend}: hierarchy_valid false at {s['phase']}")
        ts = s["timestamp_us"]
        require(isinstance(ts, (int, float)) and math.isfinite(ts) and ts >= prev_ts,
                f"{backend}: non-monotonic timestamp at {s['phase']}: {ts} < {prev_ts}")
        prev_ts = ts

        mc = s["managed_cpu"]
        doms = mc["domains"]
        for dname in EXPECTED_DOMAINS:
            require(dname in doms, f"{backend}: missing domain {dname} at {s['phase']}")

        # Independent Python rollup verification
        asset_sum = doms["BundleA"]["active_bytes"] + doms["BundleB"]["active_bytes"] + doms["Staging"]["active_bytes"]
        require(doms["Asset"]["active_bytes"] == asset_sum,
                f"{backend}:{s['phase']}: Asset rollup mismatch {doms['Asset']['active_bytes']} != {asset_sum}")
        root_sum = (doms["Core"]["active_bytes"] + doms["Scene"]["active_bytes"] +
                    doms["Render"]["active_bytes"] + doms["UI"]["active_bytes"] + doms["Asset"]["active_bytes"])
        require(mc["total_active_bytes"] == root_sum,
                f"{backend}:{s['phase']}: total_active_bytes mismatch {mc['total_active_bytes']} != {root_sum}")
        require(mc["diagnostics_tag_registry"]["all_balanced"] is True, f"{backend}:{s['phase']}: tags unbalanced")
        require(mc["diagnostics_tag_registry"]["cpu_live_bytes"] == mc["total_active_bytes"],
                f"{backend}:{s['phase']}: tag registry cpu_live != MemoryAccounting total_active")

    t0, t1, t2, t3, t4, t5 = tl

    # T0_Boot
    require(t0["managed_cpu"]["total_active_bytes"] == 0, f"{backend}: T0 managed_cpu != 0")
    require(t0["gpu"]["rhi_tracked_total_bytes"] == 0, f"{backend}: T0 gpu != 0")

    # T1_EmptyScene
    for d in ("Core", "Scene", "Render", "UI"):
        require(t1["managed_cpu"]["domains"][d]["active_bytes"] > 0, f"{backend}: T1 {d} must be > 0")
    require(t1["managed_cpu"]["domains"]["Asset"]["active_bytes"] == 0, f"{backend}: T1 Asset must be 0")
    require(t1["gpu"]["rhi_tracked_total_bytes"] > 0, f"{backend}: T1 GPU tracked bytes must be > 0")

    # T2_BundleALoaded
    require(t2["managed_cpu"]["domains"]["BundleA"]["active_bytes"] >= 1024 * 1024, f"{backend}: T2 BundleA too small")
    require(t2["managed_cpu"]["domains"]["BundleB"]["active_bytes"] == 0, f"{backend}: T2 BundleB must be 0")
    require(t2["managed_cpu"]["domains"]["Staging"]["active_bytes"] == 0, f"{backend}: T2 Staging must be 0")
    require(t2["gpu"]["rhi_tracked_total_bytes"] > t1["gpu"]["rhi_tracked_total_bytes"] + 2 * 1024 * 1024,
            f"{backend}: T2 GPU bytes did not rise by Bundle A textures")

    # T3_DualBundlePeak_AplusB
    t3d = t3["managed_cpu"]["domains"]
    t3o = t3["managed_cpu"]["asset_simultaneous_oracle"]
    require(t3d["BundleA"]["active_bytes"] > 0 and t3d["BundleB"]["active_bytes"] > 0 and t3d["Staging"]["active_bytes"] >= 98304,
            f"{backend}: T3 must have BundleA + BundleB + Staging all active simultaneously")
    require(t3d["Asset"]["peak_active_bytes"] == t3o["peak_simultaneous_bytes"],
            f"{backend}: T3 Asset peak != oracle peak")
    require(t3d["Asset"]["peak_active_bytes"] < t3o["independent_peak_sum_bytes"],
            f"{backend}: T3 simultaneous peak must be < sum of independent domain peaks (non-sum-of-peaks proof)")
    require(t3["gpu"]["rhi_tracked_total_bytes"] > t2["gpu"]["rhi_tracked_total_bytes"] + 5 * 1024 * 1024,
            f"{backend}: T3 GPU bytes did not rise by Bundle B simultaneous textures")

    # T4_BundleARetired
    t4d = t4["managed_cpu"]["domains"]
    require(t4d["BundleA"]["active_bytes"] == 0, f"{backend}: T4 BundleA must be 0 after retire")
    require(t4d["Staging"]["active_bytes"] == 0, f"{backend}: T4 Staging must be 0")
    require(t4d["BundleB"]["active_bytes"] >= 2 * 1024 * 1024, f"{backend}: T4 BundleB too small")
    require(t4["gpu"]["rhi_tracked_total_bytes"] < t3["gpu"]["rhi_tracked_total_bytes"] - 2 * 1024 * 1024,
            f"{backend}: T4 GPU bytes did not drop after retiring Bundle A textures")

    # T5_Shutdown
    require(t5["managed_cpu"]["total_active_bytes"] == 0, f"{backend}: T5 managed_cpu != 0")
    require(t5["managed_cpu"]["total_reserved_bytes"] == 0, f"{backend}: T5 managed reserved != 0")
    require(t5["gpu"]["rhi_tracked_total_bytes"] == 0, f"{backend}: T5 GPU tracked != 0")
    require(t5["gpu"]["rhi_live_total_resources"] == 0, f"{backend}: T5 GPU live resources != 0")
    require(t5["managed_cpu"]["diagnostics_tag_registry"]["gpu_est_live_bytes"] == 0,
            f"{backend}: T5 diagnostics gpu_est_live != 0")

    # WebGL2 WASM linear memory attribution checks
    for s in tl:
        wasm_mem = s["process"]["wasm_linear_memory_bytes"]
        managed = s["managed_cpu"]["total_active_bytes"]
        wasm_unm = s["attribution"]["wasm_linear_memory_unmanaged_bytes"]
        require(wasm_mem > managed and wasm_unm == wasm_mem - managed,
                f"webgl2:{s['phase']}: wasm unmanaged delta mismatch wasm={wasm_mem} managed={managed} unm={wasm_unm}")

    # Negative Test: Budget exhaustion protects old Bundle A playable
    neg = report["negative_budget_exhaustion"]
    require(neg["executed"] is True, f"{backend}: negative test did not execute")
    require(neg["budget_failures_after_oom"] >= 1 and neg["accounting_failure_records"] >= 1,
            f"{backend}: negative OOM not recorded: {neg}")
    require(neg["bundle_b_after_oom_rollback_bytes"] == 0 and neg["staging_after_oom_rollback_bytes"] == 0,
            f"{backend}: negative rollback left residual BundleB/Staging bytes: {neg}")
    require(neg["gpu_live_after_oom_rollback_bytes"] == neg["bundle_a_gpu_before_oom_bytes"],
            f"{backend}: negative rollback leaked GPU resources: {neg}")
    require(neg["old_bundle_a_still_active"] is True
            and neg["old_bundle_a_playable_step_ok"] is True
            and neg["old_bundle_a_ui_click_ok"] is True
            and neg["old_bundle_a_render_parity_ok"] is True,
            f"{backend}: old Bundle A damaged after OOM: {neg}")
    require(neg["reclaimed_now_bytes"] >= 524288
            and neg["pressure_level_before_reclaim"] == 2
            and neg["pressure_level_after_reclaim"] == 0,
            f"{backend}: MemoryPressureController reclaim failed: {neg}")
    require(neg["retry_bundle_b_succeeded"] is True
            and neg["retry_bundle_b_render_ok"] is True
            and neg["retry_peak_asset_bytes"] <= neg["fixed_budget_cap_bytes"],
            f"{backend}: retry Bundle B under same cap failed: {neg}")
    require(neg["exit_managed_live_bytes"] == 0
            and neg["exit_gpu_live_bytes"] == 0
            and neg["exit_leaks"] == 0
            and neg["exit_tags_balanced"] is True
            and neg["exit_device_clean"] is True,
            f"{backend}: negative session exit not clean: {neg}")

    return {
        "checks": report["checks"],
        "t1_managed_cpu_bytes": t1["managed_cpu"]["total_active_bytes"],
        "t2_bundle_a_cpu_bytes": t2["managed_cpu"]["domains"]["BundleA"]["active_bytes"],
        "t3_peak_managed_cpu_bytes": t3["managed_cpu"]["total_peak_active_bytes"],
        "t3_asset_simultaneous_peak_bytes": t3["managed_cpu"]["domains"]["Asset"]["peak_active_bytes"],
        "t3_asset_independent_peak_sum_bytes": t3["managed_cpu"]["asset_simultaneous_oracle"]["independent_peak_sum_bytes"],
        "t3_rhi_tracked_gpu_bytes": t3["gpu"]["rhi_tracked_total_bytes"],
        "t3_vram_usage_bytes": t3["gpu"]["device_local_vram_usage_bytes"],
        "t3_vram_budget_bytes": t3["gpu"]["device_local_vram_budget_bytes"],
        "t3_process_private_bytes": t3["process"]["private_usage_bytes"],
        "t3_third_party_live_bytes": t3["attribution"]["third_party_live_bytes"],
        "t3_third_party_live_bytes_unavailable_reason": t3["attribution"]["third_party_live_bytes_unavailable_reason"],
        "t3_third_party_unmanaged_os_bytes": t3["attribution"]["third_party_unmanaged_os_private_bytes"],
        "t3_wasm_linear_memory_bytes": t3["process"]["wasm_linear_memory_bytes"],
        "t3_wasm_unmanaged_bytes": t3["attribution"]["wasm_linear_memory_unmanaged_bytes"],
        "t3_js_heap_used_bytes": t3["process"]["js_heap_used_bytes"],
        "t5_managed_live_bytes": t5["managed_cpu"]["total_active_bytes"],
        "t5_gpu_live_bytes": t5["gpu"]["rhi_tracked_total_bytes"],
        "negative": neg,
    }


def difference(left: Image.Image | bytes, right: Image.Image | bytes) -> dict[str, int]:
    if isinstance(left, (bytes, bytearray, memoryview)) and isinstance(right, (bytes, bytearray, memoryview)):
        return difference_rgba(bytes(left), bytes(right))
    _, image_chops = try_import_pillow()
    if image_chops is not None:
        delta = image_chops.difference(left, right)
        maximum = max(high for _, high in delta.getextrema())
        count = sum(any(pixel) for pixel in delta.getdata())
        return {"maxChannel": maximum, "pixels": count}
    width, height = left.size
    require(right.size == (width, height), f"image size mismatch: {left.size} vs {right.size}")
    return difference_rgba(left.tobytes(), right.tobytes(), width, height)


def attribution_host(chrome: str, gpu: str) -> str:
    """Each machine is its own measurement series. Never compare peaks across profiles."""
    model = gpu.partition(",")[0].strip()
    if re.fullmatch(r"158\.\d+\.\d+\.\d+", chrome) and model == "NVIDIA GeForce RTX 2070":
        return "chrome158-rtx2070"
    # The RTX 3060 Ti series registers full executable builds. Only the
    # browser user agent may be reduced to MAJOR.0.0.0 (checked below).
    if chrome in ("159.0.8154.59", "159.0.8154.110", "159.0.8154.113") and model == "NVIDIA GeForce RTX 3060 Ti":
        return "chrome159-rtx3060ti"
    raise RuntimeError(f"Unregistered BUD-02 Chrome/GPU combination: {chrome!r}, {gpu!r}")


def browser_matches_host(versions: dict, result: dict) -> bool:
    # Chrome may reduce the UA to MAJOR.0.0.0. Use the executable for the exact build.
    chrome, gpu = versions["chrome"], versions["gpu"]
    attribution_host(chrome, gpu)
    agent, renderer = result.get("agent"), result.get("renderer")
    if not isinstance(agent, str) or not isinstance(renderer, str):
        return False
    builds = re.findall(r"(?:^|\s)(?:Headless)?Chrome/(\S+)", agent)
    reduced = chrome.partition(".")[0] + ".0.0.0"
    model = re.escape(gpu.partition(",")[0].strip())
    return builds in ([chrome], [reduced]) and re.fullmatch(
        rf"ANGLE \(NVIDIA, {model} \(0x[0-9A-Fa-f]+\) Direct3D11 vs_5_0 ps_5_0, D3D11\)", renderer,
    ) is not None


class Runner:
    def __init__(self, out_dir: Path) -> None:
        self.out = out_dir
        self.out.mkdir(parents=True, exist_ok=True)
        require(not _is_reparse_point(self.out), f"--output must not be a symlink or NTFS junction: {self.out}")
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        require(not _is_reparse_point(self.run), f"run dir must not be a symlink or NTFS junction: {self.run}")
        self.tc = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or BASE / "TASK-008-03/toolchain")
        require(self.tc.drive.upper() == "C:" and self.tc.is_dir(), f"expected C: toolchain mirror at {self.tc}")
        require(RMLUI_DIR.is_dir(), f"RmlUi 6.1 checkout missing at {RMLUI_DIR}")
        self.em = self.tc / "emsdk/install/emscripten"
        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        if env_em_cache:
            self.em_cache = Path(env_em_cache)
            self.em_cache.mkdir(parents=True, exist_ok=True)
        else:
            self.em_cache = self.out / "em_cache"
            seed_cache = self.tc / "emsdk/install/emscripten/cache"
            if not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
                shutil.copytree(
                    seed_cache,
                    self.em_cache,
                    dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("*.lock"),
                )
            self.em_cache.mkdir(parents=True, exist_ok=True)
            for lock_file in self.em_cache.glob("*.lock"):
                lock_file.unlink(missing_ok=True)
        self.env = os.environ.copy()
        inherited = [p for p in self.env.get("PATH", "").split(os.pathsep) if p and Path(p).drive.upper() != "F:"]
        self.env.update(
            NOVA_TOOLCHAIN_ROOT=str(self.tc),
            RMLUI_SOURCE_DIR=str(RMLUI_DIR),
            PATH=os.pathsep.join([str(self.em), str(self.tc), *inherited]),
            EM_CONFIG=str(self.tc / "emsdk/.emscripten"),
            EM_CACHE=str(self.em_cache),
            EMCC_CORES="2",
            TEMP=str(self.run),
            TMP=str(self.run),
            TMPDIR=str(self.run),
            PYTHONDONTWRITEBYTECODE="1",
        )
        self.commands: list[dict] = []
        print("Run:", self.run, flush=True)

    def execute(self, label: str, *args, cwd: Path | None = None, timeout: int = 420) -> str:
        cmd = _validate_cmd(list(RHI["wrap_command"](args)))
        valid_timeout = _validate_timeout(timeout)
        self.commands.append({"name": label, "command": cmd, "cwd": str(cwd or self.run)})
        save_json(self.run / "commands.json", self.commands)
        proc = subprocess.run(
            cmd,
            cwd=cwd or self.run,
            env=self.env,
            shell=False,
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            timeout=valid_timeout,
        )
        log = proc.stdout + proc.stderr
        (self.run / f"{label}.log").write_text(log, encoding="utf-8", newline="\n")
        require(proc.returncode == 0, f"{label}\n{log[-3500:]}")
        return log.strip()

    def build(self) -> Path:
        label = "web"
        build_dir = self.out / label
        cmake = [
            self.em / "emcmake.bat",
            "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir, "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DRMLUI_SOURCE_DIR={RMLUI_DIR.as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={(self.tc / 'ninja.exe').as_posix()}",
        ]
        print(f"[BUILD] {label} ...", flush=True)
        self.execute(label + "_configure", *cmake)
        self.execute(label + "_build", "cmake", "--build", build_dir, "--target", "bud02_memory_attribution", "-j", "6")
        return build_dir / "bin"

    def audit(self) -> dict:
        label = "web"
        build_dir = self.out / label
        commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
        main_cmd = next(x["command"] for x in commands if Path(x["file"]).name.startswith("bud02_"))
        tokens = set(main_cmd.split())
        missing = set(COMPILE_FLAGS) - tokens
        require(not missing, f"{label}: missing own compile flags {missing}")

        # Verify shared headers (bud02_alloc_ledger.hpp + bud02_suite.hpp) leak ZERO OS/GPU/RmlUi headers
        includes = [inc for inc in re.findall(r"-I\S+", main_cmd) if "backends/" not in inc]
        includes.append(f"-I{HERE.as_posix()}")
        compiler = self.em / "em++.bat"
        probe = self.run / f"{label}_shared_hdr_probe.cpp"
        probe.write_text('#include "bud02_suite.hpp"\n', encoding="utf-8", newline="\n")
        trace = self.execute(
            f"{label}_hdr_trace", compiler, *includes, *COMPILE_FLAGS, "-ffp-contract=off", "-H", "-fsyntax-only", probe
        )
        hit = FORBIDDEN_SHARED_HDR_TRACE.search(trace)
        require(hit is None, f"{label}: forbidden SDK/third-party header leaked into bud02_suite.hpp: {hit.group(0) if hit else ''}")

        # Verify own object file has ZERO STL container symbols
        obj = next((build_dir / "CMakeFiles/bud02_memory_attribution.dir").glob("bud02_*.cpp.o*"))
        nm = self.tc / "emsdk/install/bin/llvm-nm.exe"
        symbols = self.execute(label + "_symbols", nm, "-C", obj)
        sym_hit = STL_CONTAINER_SYMBOL_PATTERN.search(symbols)
        require(sym_hit is None, f"{label}: STL container symbol leaked into own TU: {sym_hit.group(0) if sym_hit else ''}")

        # Verify link map includes real engine archives & RmlUi
        link_map = (build_dir / "bud02.map").read_text(errors="replace")
        req_libs = [
            "libnova_scene.a", "libnova_asset.a", "libnova_diagnostics.a",
            "libnova_renderer_2d.a", "libnova_ui.a", "librmlui.a", "libnova_rhi.a", "libnova_rhi_webgl2.a",
        ]
        for req_lib in req_libs:
            require(req_lib in link_map, f"{label}: link map missing required archive {req_lib}")

        binary = build_dir / "bin" / "bud02_memory_attribution.wasm"
        print(f"[AUDIT] {label}: OK (ADR-0012 zero-STL, clean header trace, real engine+RmlUi archives)", flush=True)
        return {"bytes": binary.stat().st_size, "sha256": digest(binary), "linkMapSha256": digest(build_dir / "bud02.map")}

    def run_browser(self, binary_dir: Path, versions: dict) -> tuple[dict, dict]:
        (binary_dir / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = RHI["ResultServer"](binary_dir)
        server.start()
        cmd = _validate_cmd([
            str(CHROME),
            "--headless=new",
            "--enable-webgl",
            "--ignore-gpu-blocklist",
            "--enable-precise-memory-info",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-background-networking",
            f"--user-data-dir={self.run / 'chrome_profile'}",
            f"http://127.0.0.1:{server.port}/",
        ])
        save_json(self.run / "chrome-command.json", cmd)
        try:
            with (self.run / "chrome.log").open("wb") as log_file:
                proc = subprocess.Popen(cmd, cwd=self.run, env=self.env, shell=False, stdout=log_file, stderr=log_file)
                try:
                    require(server.event.wait(120), f"Chrome timeout: {server.requests}")
                finally:
                    if proc.poll() is None:
                        subprocess.run(
                            _validate_cmd(["taskkill", "/PID", str(proc.pid), "/T", "/F"]),
                            shell=False,
                            capture_output=True,
                            timeout=_validate_timeout(20),
                            env=self.env,
                        )
                    try:
                        proc.wait(timeout=_validate_timeout(15))
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=_validate_timeout(5))
        finally:
            server.stop()

        result = server.result
        save_json(self.run / "browser_raw.json", {k: v for k, v in result.items() if k != "artifacts"})
        artifacts = result.pop("artifacts", [])
        report_raw = result.pop("reportJson", None)
        require(
            not result.get("error")
            and result.get("exitCode") == 0
            and result.get("glError") == 0
            and not result.get("lost")
            and isinstance(report_raw, str)
            and len(artifacts) == len(CAPTURE_NAMES)
            and browser_matches_host(versions, result)
            and "WebGL 2.0" in result.get("version", "")
            and result.get("texImage2DCalls", 0) >= 8
            and result.get("drawCalls", 0) >= 6,
            f"Chrome WebGL2 hardware/execution gate failed: {result}",
        )
        for i, blob in enumerate(artifacts):
            (self.run / f"gl{i}.rgba").write_bytes(base64.b64decode(blob, validate=True))
        gl_report = json.loads(report_raw)
        save_json(self.run / "gl_report.json", gl_report)
        return result, gl_report

    def run_repo_gates(self) -> dict:
        docs_out = self.execute("check_docs", sys.executable, "-B", "scripts/check_docs.py", cwd=ROOT)
        docs_line = docs_out.splitlines()[-1] if docs_out else ""
        require(docs_line.startswith("OK "), f"check_docs failed: {docs_out}")

        unit_out = self.execute(
            "scripts_unittest",
            sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py",
            cwd=ROOT,
        )
        m = re.search(r"Ran (\d+) tests?", unit_out)
        ran = int(m.group(1)) if m else 0
        require(ran >= 54 and unit_out.splitlines()[-1].strip() == "OK", f"scripts unittest failed:\n{unit_out}")
        print(f"[GATES] check_docs: {docs_line} | scripts unittest: {ran}/{ran} OK", flush=True)
        return {"check_docs": docs_line, "scripts_unittest_ran": ran, "scripts_unittest_ok": True}

    def versions(self) -> dict:
        pil_image, _ = try_import_pillow()

        commands = {
            "em++": (self.em / "em++.bat", "--version"),
            "cmake": ("cmake", "--version"),
            "ninja": (self.tc / "ninja.exe", "--version"),
            "gpu": ("C:/Windows/System32/nvidia-smi.exe", "--query-gpu=name,driver_version", "--format=csv,noheader"),
        }
        ver = {name: self.execute(name + "_version", *args).splitlines()[0] for name, args in commands.items()}
        ver.update(
            chrome=RHI["file_version"](CHROME),
            python=sys.version.split()[0],
            pillow=pil_image.__version__ if pil_image is not None else "stdlib-png-fallback",
            rmlui=RMLUI_DIR.name,
        )
        ver["attribution_host"] = attribution_host(ver["chrome"], ver["gpu"])
        return ver


def main() -> None:
    pil_image, _ = try_import_pillow()

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--skip-repo-checks", action="store_true")
    args = parser.parse_args()

    try:
        out_dir = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out_dir.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out_dir):
        parser.error(f"--output must not be a symlink or NTFS junction: {out_dir}")

    stl_sources = check_stl_purity()
    print(f"[STL] ADR-0012 static source scan clean: {stl_sources}", flush=True)

    runner = Runner(out_dir)
    versions = runner.versions()

    web_bin = runner.build()
    binaries = {"web": runner.audit()}

    print(f"[RUN] WebGL2 {versions['attribution_host']} ...", flush=True)
    browser_meta, gl_report = runner.run_browser(web_bin, versions)
    gl_summary = validate_backend_report(gl_report, "webgl2")

    # Negative Case 2: Missing-counter-never-zero fault-injection self-test
    never_zero_selftest = run_missing_counter_never_zero_self_test(gl_report)
    print(f"[GUARD] Missing-counter-never-zero self-test PASS ({len(never_zero_selftest)} fault cases rejected)", flush=True)

    # Distinct bundle render & OOM recovery pixel parity checks
    gl_captures: dict[str, object] = {}
    for i, name in enumerate(CAPTURE_NAMES):
        raw = (runner.run / f"gl{i}.rgba").read_bytes()
        require(len(raw) == WIDTH * HEIGHT * 4, f"capture {name} RGBA size mismatch: {len(raw)}")
        png_path = runner.run / f"gl-{name}.png"
        if pil_image is not None:
            img = pil_image.frombytes("RGBA", (WIDTH, HEIGHT), raw)
            img.save(png_path)
            gl_captures[name] = img
        else:
            png_bytes = encode_rgba_png(WIDTH, HEIGHT, raw)
            png_path.write_bytes(png_bytes)
            dec_w, dec_h, dec_rgba = decode_rgba_png(png_path.read_bytes())
            require(
                dec_w == WIDTH and dec_h == HEIGHT and dec_rgba == raw,
                f"stdlib PNG round-trip mismatch for {name}",
            )
            gl_captures[name] = raw

    comparisons = {}
    # Bundle A and Bundle B MUST render visibly distinct scenes; OOM recovery MUST match Bundle A; retry MUST match Bundle B
    diff_ab = difference(gl_captures["bundle_a"], gl_captures["bundle_b"])
    comparisons["gl_bundle_a_vs_bundle_b"] = diff_ab
    require(diff_ab["pixels"] >= 10000, f"Bundle A and Bundle B visuals not distinct enough: {diff_ab}")
    comparisons["gl_a_vs_neg_a"] = difference(gl_captures["bundle_a"], gl_captures["neg_a_after_oom"])
    comparisons["gl_b_vs_neg_b"] = difference(gl_captures["bundle_b"], gl_captures["neg_b_after_retry"])
    require(comparisons["gl_a_vs_neg_a"]["pixels"] == 0 and comparisons["gl_b_vs_neg_b"]["pixels"] == 0,
            f"Negative OOM/retry pixel parity mismatch: {comparisons}")

    gates = None if args.skip_repo_checks else runner.run_repo_gates()

    summary = {
        "result": "PASS",
        "run": str(runner.run),
        "versions": versions,
        "stl_checked_sources": stl_sources,
        "binaries": binaries,
        "webgl2_summary": gl_summary,
        "browser_meta": {
            "agent": browser_meta.get("agent"),
            "renderer": browser_meta.get("renderer"),
            "version": browser_meta.get("version"),
            "texImage2DCalls": browser_meta.get("texImage2DCalls"),
            "bufferDataCalls": browser_meta.get("bufferDataCalls"),
            "drawCalls": browser_meta.get("drawCalls"),
        },
        "missing_counter_never_zero_selftest": never_zero_selftest,
        "comparisons": comparisons,
        "repo_gates": gates,
        "webgl2_report": gl_report,
    }
    save_json(out_dir / "summary.json", summary)
    save_json(runner.run / "summary.json", summary)
    print(
        f"BUD-02 ALL PASS | "
        f"WebGL2 T3: managed={gl_summary['t3_peak_managed_cpu_bytes']}B, "
        f"rhiGpu={gl_summary['t3_rhi_tracked_gpu_bytes']}B, "
        f"wasmMem={gl_summary['t3_wasm_linear_memory_bytes']}B, "
        f"wasmResidualIncludingUnused={gl_summary['t3_wasm_unmanaged_bytes']}B, thirdPartyLive=unavailable, "
        f"jsHeap={gl_summary['t3_js_heap_used_bytes']}B, "
        f"vram=null | "
        f"Neg OOM: oldA_playable+render=OK, reclaimed={gl_summary['negative']['reclaimed_now_bytes']}B, retry=OK, leaks=0 | "
        f"summary={out_dir / 'summary.json'}",
        flush=True,
    )


if __name__ == "__main__":
    main()
