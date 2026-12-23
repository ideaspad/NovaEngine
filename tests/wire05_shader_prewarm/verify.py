#!/usr/bin/env python3
"""SPEC-009 WIRE-05 WebGL2 Shader Prewarm, Cold vs Warm First Frame,
Cache Invalidation, and Missing-Variant Rejection/Retry Verification Suite.

Target:
  - Emscripten wasm32 + Headless Chrome 158 WebGL2 (ANGLE D3D11 RTX 2070, zero glErrors/leaks)
  - Offline Slang -> SPIR-V 1.3 -> spirv-val -> spirv-cross -> GLSL ES 300 + NVSH v1 packaging

Run from GameEngine root with Python 3.11+:
    python -B tests/wire05_shader_prewarm/verify.py
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-wire05-shader-prewarm"

RHI = runpy.run_path(str(ROOT / "tests/rhi/verify.py"))

WIDTH = 256
HEIGHT = 256
MAX_CHANNEL = 0
MAX_PIXELS = 0
CAPTURE_NAMES = ("cold", "warm", "rebuilt_driver", "rebuilt_build", "retry")

# NVSH v1 wire constants matching engine/rendering/shader/shader_artifact.hpp
NVSH_MAGIC = 0x4853564E
NVSH_VERSION = 1
NVSH_HEADER_SIZE = 88
NVSH_ENTRY_SIZE = 176
NVSH_UNIFORM_REMAP_SIZE = 20
NVSH_SAMPLER_REMAP_SIZE = 28

BACKEND_ENUM = {"Auto": 0, "Null": 1, "WebGL2": 2, "Vulkan": 3, "D3D12": 4, "Metal": 5, "WebGPU": 6}
STAGE_ENUM = {"vertex": 1, "fragment": 2, "compute": 4}
FORMAT_ENUM = {"Spirv13": 1, "GlslEs300": 2, "Dxil": 3}
SURFACE_ENUM = {"direct": 0, "fbo": 1}

RUNTIME_GPU_VENDOR_ID = 0x10DE
RUNTIME_DEVICE_ID = 0x1F02
RUNTIME_DRIVER_VERSION = "560.94"
RUNTIME_ENGINE_CACHE_VERSION = 1
RUNTIME_BUILD_ID = "wire05-build-v1"
STALE_DRIVER_VERSION = "555.00"
STALE_BUILD_ID = "wire05-build-stale-00"

COMPILE_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
FORBIDDEN_TRACE = re.compile(
    r"[/\\](windows\.h|vulkan\w*\.h|gl\.h|gl3\.h|emscripten\.h|glfw3?\.h|SDL\w*\.h|imgui\w*\.h|"
    r"d3d\w+\.h|dxgi\.h|scripting|editor|shells|third_party)[/\\\s]?",
    re.I,
)
STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:__2::)?(?:vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<"
    r"|__cxa_throw|__gxx_personality|_ZTI|_ZTS"
)
ALLOWED_INCLUDES = {
    "inttypes.h", "stddef.h", "stdint.h", "stdio.h", "string.h",
    "emscripten/emscripten.h",
    "commands/command_encoder.hpp", "core/pipeline_cache.hpp", "device/device_base.hpp", "memory/allocator.hpp",
    "packed_assets.hpp", "sequence/span.hpp", "shader/shader.hpp",
    "text/string_view.hpp", "webgl2_device.hpp", "wire05_scene.hpp",
}


def find_chrome() -> Path:
    env_chrome = os.environ.get("NOVA_CHROME", "").strip()
    if env_chrome:
        p = Path(env_chrome)
        if p.is_file():
            return p
    for name in ("chrome", "chrome.exe", "google-chrome", "chromium"):
        found = shutil.which(name)
        if found:
            return Path(found)
    for cand in (
        Path(r"C:\Program Files\Google\Chrome\Application\chrome.exe"),
        Path(r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe"),
    ):
        if cand.is_file():
            return cand
    raise RuntimeError("Chrome executable not found; set NOVA_CHROME or add chrome to PATH")


def parse_major_version(text: str) -> int:
    m = re.search(r"(\d+)\.", text)
    return int(m.group(1)) if m else 0


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def digest(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def save_json(path: Path, value: object) -> None:
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def scan_own_cpp(paths: list[Path]) -> None:
    for path in paths:
        text = path.read_text(encoding="utf-8")
        require(not re.search(r"\bstd\b|__gnu_cxx", text), f"ADR-0012 STL namespace violation in {path}")
        for header in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)', text, re.M):
            require(header in ALLOWED_INCLUDES, f"unexpected include '{header}' in {path}")


def compute_canonical_variant_hash64(
    *,
    shader_id: str,
    variant_key: str,
    entry_point: str,
    stage_code: int,
    backend_code: int,
    format_code: int,
    surface_code: int,
    layout_sha256: bytes,
    payload_sha256: bytes,
) -> int:
    h = hashlib.sha256()
    h.update(b"NVSHVAR1")
    for text in (shader_id, variant_key, entry_point):
        b = text.encode("utf-8")
        h.update(struct.pack("<Q", len(b)))
        if b:
            h.update(b)
    h.update(struct.pack("<IBBBB", stage_code, backend_code, format_code, surface_code, 1))
    h.update(layout_sha256)
    h.update(payload_sha256)
    val = struct.unpack("<Q", h.digest()[:8])[0]
    return 1 if val == 0 else val


def pack_nvsh_bundle(bundle_backend: str, entries: list[dict]) -> bytes:
    """Serialize offline-compiled shader entries into NVSH v1 wire bytes."""
    str_table = bytearray()

    def add_str(text: str) -> tuple[int, int]:
        raw = text.encode("utf-8")
        off = len(str_table)
        str_table.extend(raw)
        str_table.append(0)
        return off, len(raw)

    wire_entries = []
    wire_uniforms = []
    wire_samplers = []
    payload_cursor = 0

    for item in entries:
        sid_off, sid_len = add_str(item["shaderId"])
        vk_off, vk_len = add_str(item["variantKey"])
        ep_off, ep_len = add_str(item["entryPoint"])

        u_start = len(wire_uniforms)
        for u in item.get("uniformBlocks", ()):
            name_off, name_len = add_str(u["block"])
            wire_uniforms.append((u["group"], u["binding"], u["uniformBlock"], name_off, name_len))
        u_len = len(wire_uniforms) - u_start

        s_start = len(wire_samplers)
        for s in item.get("combinedSamplers", ()):
            name_off, name_len = add_str(s["uniform"])
            wire_samplers.append(
                (s["image"][0], s["image"][1], s["sampler"][0], s["sampler"][1], s["textureUnit"], name_off, name_len)
            )
        s_len = len(wire_samplers) - s_start

        payload_cursor = (payload_cursor + 3) & ~3
        payload = item["payload"]
        payload_rel_off = payload_cursor
        payload_cursor += len(payload)

        payload_sha = hashlib.sha256(payload).digest()
        reflection_sha = bytes.fromhex(item["reflectionSha256"])
        layout_sha = bytes.fromhex(item["layoutSha256"])
        stage_code = STAGE_ENUM[item["stage"]]
        backend_code = BACKEND_ENUM[item["targetBackend"]]
        format_code = FORMAT_ENUM[item["payloadFormat"]]
        surface_code = SURFACE_ENUM[item["surface"]]
        vhash64 = compute_canonical_variant_hash64(
            shader_id=item["shaderId"],
            variant_key=item["variantKey"],
            entry_point=item["entryPoint"],
            stage_code=stage_code,
            backend_code=backend_code,
            format_code=format_code,
            surface_code=surface_code,
            layout_sha256=layout_sha,
            payload_sha256=payload_sha,
        )
        flags = 1 if item.get("compiled", True) else 0
        if item.get("fixupClipspace", False):
            flags |= 2
        if item.get("flipVertY", False):
            flags |= 4

        wire_entries.append({
            "sid_off": sid_off,
            "sid_len": sid_len,
            "vk_off": vk_off,
            "vk_len": vk_len,
            "ep_off": ep_off,
            "ep_len": ep_len,
            "stage_code": stage_code,
            "backend_code": backend_code,
            "format_code": format_code,
            "surface_code": surface_code,
            "flags": flags,
            "sampler_slots": item.get("samplerSlots", 0),
            "ubo_count": item.get("uniformBlockCount", 0),
            "vattr_count": item.get("vertexAttributeCount", 0),
            "payload_rel_off": payload_rel_off,
            "payload": payload,
            "u_start": u_start,
            "u_len": u_len,
            "s_start": s_start,
            "s_len": s_len,
            "vhash64": vhash64,
            "payload_sha": payload_sha,
            "reflection_sha": reflection_sha,
            "layout_sha": layout_sha,
        })

    entry_offset = NVSH_HEADER_SIZE
    uniform_offset = entry_offset + len(wire_entries) * NVSH_ENTRY_SIZE
    sampler_offset = uniform_offset + len(wire_uniforms) * NVSH_UNIFORM_REMAP_SIZE
    string_offset = sampler_offset + len(wire_samplers) * NVSH_SAMPLER_REMAP_SIZE
    payload_region_offset = (string_offset + len(str_table) + 3) & ~3
    total_size = payload_region_offset + payload_cursor

    buf = bytearray(total_size)
    struct.pack_into(
        "<IHHIB3xIIIIIIIIII",
        buf,
        0,
        NVSH_MAGIC,
        NVSH_VERSION,
        0,
        NVSH_HEADER_SIZE,
        BACKEND_ENUM[bundle_backend],
        total_size,
        len(wire_entries),
        entry_offset,
        len(wire_uniforms),
        uniform_offset,
        len(wire_samplers),
        sampler_offset,
        string_offset,
        len(str_table),
        payload_region_offset,
    )

    for i, e in enumerate(wire_entries):
        off = entry_offset + i * NVSH_ENTRY_SIZE
        abs_payload_off = payload_region_offset + e["payload_rel_off"]
        struct.pack_into(
            "<IIIIIIIBBBB I HHHH IIIIIII Q",
            buf,
            off,
            e["sid_off"],
            e["sid_len"],
            e["vk_off"],
            e["vk_len"],
            e["ep_off"],
            e["ep_len"],
            e["stage_code"],
            e["backend_code"],
            e["format_code"],
            e["surface_code"],
            0,
            e["flags"],
            e["sampler_slots"],
            e["ubo_count"],
            e["vattr_count"],
            0,
            abs_payload_off,
            len(e["payload"]),
            e["u_start"],
            e["u_len"],
            e["s_start"],
            e["s_len"],
            0,
            e["vhash64"],
        )
        buf[off + 80 : off + 112] = e["payload_sha"]
        buf[off + 112 : off + 144] = e["reflection_sha"]
        buf[off + 144 : off + 176] = e["layout_sha"]
        buf[abs_payload_off : abs_payload_off + len(e["payload"])] = e["payload"]

    for i, u in enumerate(wire_uniforms):
        struct.pack_into("<IIIII", buf, uniform_offset + i * NVSH_UNIFORM_REMAP_SIZE, *u)

    for i, s in enumerate(wire_samplers):
        struct.pack_into("<IIIIIII", buf, sampler_offset + i * NVSH_SAMPLER_REMAP_SIZE, *s)

    buf[string_offset : string_offset + len(str_table)] = str_table

    bundle_digest = hashlib.sha256(buf).digest()
    buf[56:88] = bundle_digest
    return bytes(buf)


def parse_kv_lines(lines: list[str], prefix: str) -> list[dict]:
    records = []
    for line in lines:
        if not line.startswith(prefix + " "):
            continue
        item: dict[str, object] = {}
        for token in line.split()[1:]:
            if "=" not in token:
                continue
            k, v = token.split("=", 1)
            if re.fullmatch(r"-?\d+", v):
                item[k] = int(v)
            elif re.fullmatch(r"-?\d+\.\d+", v):
                item[k] = float(v)
            else:
                item[k] = v
        records.append(item)
    return records


def difference(left: Image.Image, right: Image.Image) -> dict[str, int]:
    delta = ImageChops.difference(left, right)
    maximum = max(high for _, high in delta.getextrema())
    count = sum(any(pixel) for pixel in delta.getdata())
    return {"maxChannel": maximum, "pixels": count}


def verify_pixel_probes(img: Image.Image, label: str) -> dict[str, list[int]]:
    expected = {
        "bg_4_4": (16, 24, 36, 255),
        "sprite_base_tl": (80, 48, 64, 255),
        "sdf_text_tr_center": (32, 224, 192, 255),
        "sdf_text_tr_margin": (16, 24, 36, 255),
        "rmlui_bl": (200, 60, 20, 255),
        "sprite_bright2_br_top": (128, 160, 80, 255),
        "sprite_bright3_br_bot": (192, 240, 120, 255),
    }
    coords = {
        "bg_4_4": (4, 4),
        "sprite_base_tl": (64, 64),
        "sdf_text_tr_center": (192, 64),
        "sdf_text_tr_margin": (146, 20),
        "rmlui_bl": (64, 192),
        "sprite_bright2_br_top": (192, 162),
        "sprite_bright3_br_bot": (192, 220),
    }
    probes = {}
    for name, pt in coords.items():
        actual = img.getpixel(pt)
        probes[name] = list(actual)
        require(actual == expected[name], f"{label} probe {name} at {pt}: expected={expected[name]} got={actual}")
    return probes


def emit_byte_array(name: str, data: bytes) -> str:
    body = ",".join(str(b) for b in data)
    return f"alignas(4) inline const uint8_t {name}[] = {{{body}, 0}};"


def verify_backend_records(lines: list[str], label: str, expected_bundle_sha: str) -> dict:
    mounts = parse_kv_lines(lines, "bundle_mount")
    require(len(mounts) == 1 and mounts[0].get("accepted") == 8 and mounts[0].get("sha256") == expected_bundle_sha,
            f"{label}: bundle_mount mismatch: {mounts} expected_sha={expected_bundle_sha}")

    warmups = parse_kv_lines(lines, "warmup")
    # This WebGL2 device cannot attest to a vendor/device/driver tuple. The
    # offline fixture's matching config must not authorize a disk cache hit.
    require(lines.count("manifest_replay hits=8 resetRequired=0") == 1,
            f"{label}: same-session cache replay failed")
    require(len(warmups) == 1 and warmups[0].get("identityAvailable") == 0
            and warmups[0].get("compatible") == 0 and warmups[0].get("resetRequired") == 1
            and warmups[0].get("succeeded") == 8 and warmups[0].get("failed") == 0
            and warmups[0].get("fallback") == 0 and warmups[0].get("invalidations") == 1,
            f"{label}: warmup report mismatch: {warmups}")

    frame_rows = parse_kv_lines(lines, "first_frame")
    cold_trials = sorted([r for r in frame_rows if r.get("mode") == "cold"], key=lambda x: x.get("trial", 0))
    warm_trials = sorted([r for r in frame_rows if r.get("mode") == "warm"], key=lambda x: x.get("trial", 0))
    require(len(cold_trials) == 3 and len(warm_trials) == 3,
            f"{label}: expected 3 cold and 3 warm trials, got cold={len(cold_trials)} warm={len(warm_trials)}")

    for c_rec, w_rec in zip(cold_trials, warm_trials, strict=True):
        require(c_rec["newModules"] == 8 and c_rec["newPipelines"] == 5 and c_rec["liveModules"] == 8
                and c_rec["firstFrameUs"] > 0.0,
                f"{label}: cold trial invalid: {c_rec}")
        require(w_rec["newModules"] == 0 and w_rec["newPipelines"] == 0 and w_rec["cacheHits"] == 10
                and w_rec["liveModules"] == 8 and w_rec["prewarmUs"] > 0.0 and w_rec["firstFrameUs"] > 0.0,
                f"{label}: warm trial invalid: {w_rec}")
        c_prep = c_rec["shaderAcquireUs"] + c_rec["pipelineCreateUs"]
        w_prep = w_rec["shaderAcquireUs"] + w_rec["pipelineCreateUs"]
        require(w_prep < c_prep,
                f"{label}: expected warm in-frame shader+PSO prep ({w_prep}us) < cold ({c_prep}us)")

    def median(vals: list[float]) -> float:
        s = sorted(vals)
        return s[len(s) // 2]

    cold_med = median([r["firstFrameUs"] for r in cold_trials])
    warm_med = median([r["firstFrameUs"] for r in warm_trials])
    cold_prep_med = median([r["shaderAcquireUs"] + r["pipelineCreateUs"] for r in cold_trials])
    warm_prep_med = median([r["shaderAcquireUs"] + r["pipelineCreateUs"] for r in warm_trials])
    require(warm_med < cold_med,
            f"{label}: expected median warm firstFrameUs ({warm_med}) < median cold firstFrameUs ({cold_med})")
    speedup = cold_med / warm_med
    prep_speedup = cold_prep_med / warm_prep_med if warm_prep_med > 0 else None
    cold = cold_trials[0]
    warm = warm_trials[0]

    invalidations = {r["case"]: r for r in parse_kv_lines(lines, "neg_cache_invalidate")}
    require(set(invalidations.keys()) == {"stale_driver", "stale_build"},
            f"{label}: missing stale cache invalidation records: {invalidations}")
    for case_name, exp_inv in (("stale_driver", 2), ("stale_build", 3)):
        rec = invalidations[case_name]
        require(rec["compatible"] == 0 and rec["resetRequired"] == 1 and rec["destroyedOldModules"] == 8
                and rec["rebuiltModules"] == 8 and rec["distinctModules"] == 10
                and rec["distinctPipelines"] == 5 and rec["invalidations"] == exp_inv,
                f"{label}: stale cache invalidation {case_name} failed: {rec}")

    missing_recs = parse_kv_lines(lines, "neg_missing_required")
    require(len(missing_recs) == 1, f"{label}: missing neg_missing_required record")
    mr = missing_recs[0]
    require(mr["rejectedWarmup"] == 1 and mr["errorCode"] == 2 and mr["failedEntries"] == 1
            and mr["fallbackUsed"] == 0 and mr["rejectedDirect"] == 1
            and mr["liveShadersAfterCleanup"] == 0 and mr["livePipelinesAfterCleanup"] == 0
            and mr["modulesCreated"] == mr["modulesDestroyed"],
            f"{label}: missing required variant reject check failed: {mr}")

    require("project_gate rejectedFragment=1 missingLast=1" in lines and mr["modulesCreated"] == 0,
            f"{label}: failed package must leave zero published modules")
    retry_recs = parse_kv_lines(lines, "retry_after_patch")
    require(len(retry_recs) == 1, f"{label}: missing retry_after_patch record")
    rr = retry_recs[0]
    require(rr["mountedBundles"] == 2 and rr["succeeded"] == 8 and rr["failed"] == 0
            and rr["fallbackUsed"] == 0 and rr["liveModules"] == 8,
            f"{label}: retry_after_patch check failed: {rr}")

    repeat = parse_kv_lines(lines, "tail_draw")
    require(len(repeat) == 4 and all(r["hits"] == 10 and r["newModules"] == 0
            and r["newPipelines"] == 0 and r["pixelDiff"] == 0 for r in repeat),
            f"{label}: subsequent draw mismatch: {repeat}")
    prep = parse_kv_lines(lines, "preparation")
    require(len(prep) == 3 and "content_rejected cases=5 blendRejected=2" in lines,
            f"{label}: prewarm checks missing")
    cleans = parse_kv_lines(lines, "device_clean")
    require(len(cleans) == 2 and all(c["live"] == 0 and c["pending"] == 0 for c in cleans),
            f"{label}: device_clean failed: {cleans}")
    require("leaks=0 bytes=0 invalid=0" in lines, f"{label}: heap leak check failed")

    return {
        "medianPrewarmUs": median([r["prewarmUs"] for r in warm_trials]),
        "medianWarmIncludingPrewarmUs": median([r["prewarmUs"] + r["firstFrameUs"] for r in warm_trials]),
        "contentGate": parse_kv_lines(lines, "content_rejected")[0],
        "projectGate": parse_kv_lines(lines, "project_gate")[0],
        "tailDraws": repeat,
        "preparation": prep,
        "bundleMount": mounts[0],
        "warmup": warmups[0],
        "coldFirstFrame": cold,
        "warmFirstFrame": warm,
        "coldTrials": cold_trials,
        "warmTrials": warm_trials,
        "coldMedianFirstFrameUs": round(cold_med, 3),
        "warmMedianFirstFrameUs": round(warm_med, 3),
        "coldMedianPrepUs": round(cold_prep_med, 3),
        "warmMedianPrepUs": round(warm_prep_med, 3),
        "coldToWarmSpeedup": round(speedup, 2),
        "coldToWarmPrepSpeedup": round(prep_speedup, 2) if prep_speedup is not None else None,
        "rebuildThroughSubmit": parse_kv_lines(lines, "rebuild"),
        "staleCacheInvalidation": invalidations,
        "missingRequiredReject": mr,
        "retryAfterPatch": rr,
        "deviceClean": cleans,
    }


class Runner:
    def __init__(self, out_dir: Path) -> None:
        self.out = out_dir
        self.out.mkdir(parents=True, exist_ok=True)
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        self.env = os.environ.copy()

        # Preserve provisioned PATH entries (including env3.ps1 / F: tools); prepend NOVA_TOOLCHAIN_ROOT if set.
        existing_parts = [p for p in self.env.get("PATH", "").split(os.pathsep) if p]
        prepend_parts: list[str] = []
        tc_raw = self.env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        seed_cache: Path | None = None
        if tc_raw and Path(tc_raw).is_dir():
            tc_root = Path(tc_raw)
            for cand in (
                tc_root / "emsdk" / "install" / "emscripten",
                tc_root / "emsdk" / "install" / "bin",
                tc_root / "emsdk" / "upstream" / "emscripten",
                tc_root / "emsdk" / "upstream" / "bin",
                tc_root,
            ):
                if cand.is_dir():
                    prepend_parts.append(str(cand))
            em_cfg = tc_root / "emsdk" / ".emscripten"
            if em_cfg.is_file() and not self.env.get("EM_CONFIG"):
                self.env["EM_CONFIG"] = str(em_cfg)
            sc = tc_root / "emsdk" / "install" / "emscripten" / "cache"
            if sc.is_dir():
                seed_cache = sc

        combined_path = os.pathsep.join([*prepend_parts, *existing_parts])
        self.empp_exe = shutil.which("em++", path=combined_path)
        self.emcmake_exe = shutil.which("emcmake", path=combined_path)
        self.llvm_nm_exe = shutil.which("llvm-nm", path=combined_path)
        self.cmake_exe = shutil.which("cmake", path=combined_path)
        self.ninja_exe = shutil.which("ninja", path=combined_path)
        require(bool(self.empp_exe and self.emcmake_exe and self.cmake_exe and self.ninja_exe and self.llvm_nm_exe),
                f"missing required Emscripten/CMake/Ninja/llvm-nm tools in PATH (em++={self.empp_exe}, emcmake={self.emcmake_exe}, cmake={self.cmake_exe}, ninja={self.ninja_exe}, llvm-nm={self.llvm_nm_exe})")

        env_em_cache = self.env.get("EM_CACHE", "").strip()
        if env_em_cache and Path(env_em_cache).is_dir():
            self.em_cache = Path(env_em_cache)
        else:
            self.em_cache = self.out / "em_cache"
            if not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache and seed_cache.is_dir():
                shutil.copytree(
                    seed_cache,
                    self.em_cache,
                    dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("*.lock"),
                )
            self.em_cache.mkdir(parents=True, exist_ok=True)
            for lock_file in self.em_cache.glob("*.lock"):
                lock_file.unlink(missing_ok=True)

        self.env.update(
            PATH=combined_path,
            EM_CACHE=str(self.em_cache),
            TEMP=str(self.run),
            TMP=str(self.run),
            TMPDIR=str(self.run),
            PYTHONDONTWRITEBYTECODE="1",
        )
        self.chrome = find_chrome()
        self.commands: list[dict] = []
        print("Run:", self.run, flush=True)

    def execute(self, label: str, *args, cwd: Path | None = None) -> str:
        cmd = RHI["wrap_command"](args)
        self.commands.append({"name": label, "command": cmd, "cwd": str(cwd or self.run)})
        save_json(self.run / "commands.json", self.commands)
        proc = subprocess.run(
            cmd,
            cwd=cwd or self.run,
            env=self.env,
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            timeout=360,
        )
        log = proc.stdout + proc.stderr
        (self.run / f"{label}.log").write_text(log, encoding="utf-8", newline="\n")
        require(proc.returncode == 0, f"{label}\n{log[-3500:]}")
        return log.strip()

    def generate_offline_packages(self) -> dict:
        """Invoke REAL tools/shader_compiler + tools/project_builder/nova_builder/prewarm.py."""
        sys.path.insert(0, str(ROOT / "tools" / "shader_compiler"))
        sys.path.insert(0, str(ROOT / "tools" / "project_builder"))
        from nova_shader.compiler import Compiler, load_variant
        from nova_shader.request import Request
        from nova_builder.prewarm import build_pso_prewarm_table
        from nova_builder.profiles import ResolveError

        shader_out = self.run / "offline_shaders"
        shader_out.mkdir(parents=True, exist_ok=True)

        base = "tools/shader_compiler/fixtures/"
        specs = [
            ("sprite_vs_direct",  "kKeySpriteVs",        Request("sprite",   base + "sprite.slang",   "vertexMain",   "vertex",   surface="direct"), "bootstrap", True),
            ("sprite_fs_base",    "kKeySpriteFsBase",    Request("sprite",   base + "sprite.slang",   "fragmentMain", "fragment", surface="direct"), "bootstrap", True),
            ("sdf_text_vs_dir",   "kKeySdfTextVs",       Request("sdf_text", base + "sdf_text.slang", "vertexMain",   "vertex",   surface="direct"), "bootstrap", True),
            ("sdf_text_fs_base",  "kKeySdfTextFsBase",   Request("sdf_text", base + "sdf_text.slang", "fragmentMain", "fragment", surface="direct"), "bootstrap", True),
            ("rmlui_vs_direct",   "kKeyRmluiVs",         Request("rmlui",    base + "rmlui.slang",    "vertexMain",   "vertex",   surface="direct"), "scene",     False),
            ("rmlui_fs_base",     "kKeyRmluiFsBase",     Request("rmlui",    base + "rmlui.slang",    "fragmentMain", "fragment", surface="direct"), "scene",     False),
            ("sprite_fs_bright2", "kKeySpriteFsBright2", Request("sprite",   base + "sprite.slang",   "fragmentMain", "fragment", ("BRIGHT=2",), surface="direct"), "scene",    False),
            ("sprite_fs_bright3", "kKeySpriteFsBright3", Request("sprite",   base + "sprite.slang",   "fragmentMain", "fragment", ("BRIGHT=3",), surface="direct"), "optional", False),
        ]

        compiler = Compiler(shader_out, root=ROOT)
        products = compiler.build([req for _, _, req, _, _ in specs], replace=True)
        require(len(products) == len(specs), f"expected {len(specs)} shader products, got {len(products)}")

        gl_entries: list[dict] = []
        prewarm_variants: list[dict] = []
        required_keys: list[str] = []
        const_map: dict[str, str] = {}

        for (alias, cpp_const, _req, tier, is_required), product in zip(specs, products, strict=True):
            verified = load_variant(
                shader_out,
                product.record["shaderId"],
                product.record["variantKey"],
                expected_reflection=product.record["reflectionSha256"],
                root=ROOT,
            )
            require(verified.es is not None, f"expected GLSL ES 300 output for {alias}")
            refl = verified.reflection
            surface = refl["request"]["surface"]
            vattr_count = len(refl["vertexLayout"]["attributes"])
            orient_str = "fbo" if surface == "fbo" else "default_fb"
            defines_list = [f"{k}={v}" for k, v in sorted(refl["request"]["defines"].items())]
            vkey = verified.record["variantIdentities"]["WebGL2"]
            const_map[cpp_const] = vkey
            if is_required:
                required_keys.append(vkey)

            remap = refl["backendBindingRemap"]
            gl_item = {
                "alias": alias,
                "shaderId": verified.record["shaderId"],
                "variantKey": vkey,
                "entryPoint": refl["entry"],
                "stage": refl["stage"],
                "targetBackend": "WebGL2",
                "payloadFormat": "GlslEs300",
                "surface": surface,
                "compiled": True,
                "fixupClipspace": bool(remap["fixupClipspace"]),
                "flipVertY": bool(remap["flipVertY"]),
                "samplerSlots": len(remap["combinedSamplers"]),
                "uniformBlockCount": len(remap["uniformBlocks"]),
                "vertexAttributeCount": vattr_count,
                "payload": verified.es,
                "reflectionSha256": verified.record["reflectionSha256"],
                "layoutSha256": verified.record["layoutSha256"],
                "uniformBlocks": remap["uniformBlocks"],
                "combinedSamplers": remap["combinedSamplers"],
            }
            gl_entries.append(gl_item)
            prewarm_variants.append({
                "variantKey": vkey,
                "shaderHash": verified.record["inputDigest"],
                "defines": defines_list,
                "layout": verified.record["layoutSha256"],
                "passRtFormats": ["RGBA8_UNORM"],
                "vertexLayout": "pos3_uv2_col4" if vattr_count else "none",
                "backend": "WebGL2",
                "compilerVersion": compiler.tools.identity["versions"]["slangc"],
                "outputOrientation": orient_str,
                "samplerSlots": len(remap["combinedSamplers"]),
                "binaryHash": verified.record["glslEs300Sha256"],
                "tier": tier,
                "compiled": True,
            })

        base_cfg = {
            "gpuVendorId": RUNTIME_GPU_VENDOR_ID,
            "deviceId": RUNTIME_DEVICE_ID,
            "driverVersion": RUNTIME_DRIVER_VERSION,
            "requiredShaderVariants": required_keys,
            "shaderVariants": prewarm_variants,
        }

        # Offline EXPORT-08 gate: missing required variant must block packaging for WebGL2.
        bad_cfg = dict(base_cfg, requiredShaderVariants=[*required_keys, "missing_required_gate_probe"])
        try:
            build_pso_prewarm_table(
                project_config=bad_cfg,
                target="web",
                gpu_backend="WebGL2",
                build_id=RUNTIME_BUILD_ID,
                engine_cache_version=RUNTIME_ENGINE_CACHE_VERSION,
            )
        except ResolveError as exc:
            require(exc.code == "uncompiled_shader_variant", f"unexpected ResolveError: {exc.code}")
        else:
            raise RuntimeError("prewarm.py failed to block missing required variant for WebGL2")

        stale_driver_cfg = dict(base_cfg, driverVersion=STALE_DRIVER_VERSION)

        artifacts_dir = self.run / "packed_artifacts"
        artifacts_dir.mkdir(parents=True, exist_ok=True)
        summary: dict[str, object] = {
            "toolchainVersions": compiler.tools.identity["versions"],
            "compiledProducts": len(products),
            "offlineExport08GateBlocked": True,
            "variantKeys": const_map,
            "backends": {},
        }

        for backend_key, backend_name, target_name, entries in (
            ("webgl2", "WebGL2", "web", gl_entries),
        ):
            missing_entries = [e for e in entries if e["alias"] != "sdf_text_fs_base"]
            patch_entries = [e for e in entries if e["alias"] == "sdf_text_fs_base"]
            require(len(missing_entries) == 7 and len(patch_entries) == 1, "expected 7+1 split for missing/patch test")

            full_bytes = pack_nvsh_bundle(backend_name, entries)
            # A self-consistent NVSH with the same key but different fragment bytes.
            wrong = [dict(e) for e in entries]
            base_fs = next(e for e in wrong if e["alias"] == "sprite_fs_base")
            base_fs["payload"] = next(e["payload"] for e in entries if e["alias"] == "sprite_fs_bright2")
            wrong_bytes = pack_nvsh_bundle(backend_name, wrong)
            (artifacts_dir / "wrong_fragment.nvsh").write_bytes(wrong_bytes)
            missing_bytes = pack_nvsh_bundle(backend_name, missing_entries)
            patch_bytes = pack_nvsh_bundle(backend_name, patch_entries)

            valid_manifest = build_pso_prewarm_table(
                project_config=base_cfg,
                target=target_name,
                gpu_backend=backend_name,
                build_id=RUNTIME_BUILD_ID,
                engine_cache_version=RUNTIME_ENGINE_CACHE_VERSION,
            )
            stale_driver_manifest = build_pso_prewarm_table(
                project_config=stale_driver_cfg,
                target=target_name,
                gpu_backend=backend_name,
                build_id=RUNTIME_BUILD_ID,
                engine_cache_version=RUNTIME_ENGINE_CACHE_VERSION,
            )
            stale_build_manifest = build_pso_prewarm_table(
                project_config=base_cfg,
                target=target_name,
                gpu_backend=backend_name,
                build_id=STALE_BUILD_ID,
                engine_cache_version=RUNTIME_ENGINE_CACHE_VERSION,
            )

            # Exercise the module-reader contract independently of the v1 builder's field whitelist.
            by_key = {item["variantKey"]: item for item in entries}
            for manifest in (valid_manifest, stale_driver_manifest, stale_build_manifest):
                for tier in manifest["tiers"].values():
                    for row in tier:
                        module = by_key[row["variantKey"]]
                        row.update(stage=module["stage"], reflectionSha256=module["reflectionSha256"])
            valid_json = (json.dumps(valid_manifest, indent=2, sort_keys=True) + "\n").encode("utf-8")
            stale_driver_json = (json.dumps(stale_driver_manifest, indent=2, sort_keys=True) + "\n").encode("utf-8")
            stale_build_json = (json.dumps(stale_build_manifest, indent=2, sort_keys=True) + "\n").encode("utf-8")

            p_full = artifacts_dir / f"shaders_{backend_key}_full.nvsh"
            truncated = json.loads(valid_json)
            last_key = truncated["tiers"]["bootstrap"].pop()["variantKey"]
            require(last_key == max(required_keys), "expected sorted bootstrap tier")
            truncated["totalVariants"] -= 1
            truncated_json = json.dumps(truncated, sort_keys=True).encode()
            (artifacts_dir / "missing_sorted_last.json").write_bytes(truncated_json)
            rejected = {}
            for name, key, field, value in (
                ("Fragment", "kKeySpriteFsBase", "binaryHash",
                 sha256_bytes(by_key[const_map["kKeySpriteFsBright2"]]["payload"])),
                ("Direction", "kKeySpriteVs", "outputOrientation", "fbo"),
                ("Layout", "kKeySpriteVs", "layout", "1" * 64),
                ("Stage", "kKeySpriteVs", "stage", "fragment"),
                ("Reflection", "kKeySpriteVs", "reflectionSha256", "2" * 64),
            ):
                bad = json.loads(valid_json)
                row = next(r for r in bad["tiers"]["bootstrap"] if r["variantKey"] == const_map[key])
                require(row[field] != value, f"{name} negative must change content")
                row[field] = value
                rejected[name] = json.dumps(bad, sort_keys=True).encode()
                (artifacts_dir / f"reject_{name}.json").write_bytes(rejected[name])
            p_missing = artifacts_dir / f"shaders_{backend_key}_missing_req.nvsh"
            p_patch = artifacts_dir / f"shaders_{backend_key}_patch_req.nvsh"
            p_valid = artifacts_dir / f"pso_prewarm_{backend_key}.json"
            p_stale_drv = artifacts_dir / f"pso_prewarm_{backend_key}_stale_driver.json"
            p_stale_bld = artifacts_dir / f"pso_prewarm_{backend_key}_stale_build.json"

            p_full.write_bytes(full_bytes)
            p_missing.write_bytes(missing_bytes)
            p_patch.write_bytes(patch_bytes)
            p_valid.write_bytes(valid_json)
            p_stale_drv.write_bytes(stale_driver_json)
            p_stale_bld.write_bytes(stale_build_json)

            hdr = self.out / "packed" / backend_key / "packed_assets.hpp"
            hdr.parent.mkdir(parents=True, exist_ok=True)
            lines = [
                "#pragma once",
                "#include <stdint.h>",
                '#include "sequence/span.hpp"',
                '#include "text/string_view.hpp"',
                "",
                "namespace nova::wire05_shader_prewarm {",
                f"inline constexpr uint32_t kRuntimeGpuVendorId = {RUNTIME_GPU_VENDOR_ID}u;",
                f"inline constexpr uint32_t kRuntimeDeviceId = {RUNTIME_DEVICE_ID}u;",
                f'inline constexpr const char* kRuntimeDriverVersion = "{RUNTIME_DRIVER_VERSION}";',
                f"inline constexpr uint32_t kRuntimeEngineCacheVersion = {RUNTIME_ENGINE_CACHE_VERSION}u;",
                f'inline constexpr const char* kRuntimeBuildId = "{RUNTIME_BUILD_ID}";',
            ]
            for cpp_const, vkey in const_map.items():
                lines.append(f'inline constexpr const char* {cpp_const} = "{vkey}";')
            lines.extend([
                *(emit_byte_array("kBad" + name, data) for name, data in rejected.items()),
                emit_byte_array("kFullBundleBytes", full_bytes),
                emit_byte_array("kWrongFragment", wrong_bytes),
                emit_byte_array("kTruncatedManifest", truncated_json),
                emit_byte_array("kMissingReqBundleBytes", missing_bytes),
                emit_byte_array("kPatchReqBundleBytes", patch_bytes),
                emit_byte_array("kValidManifestBytes", valid_json),
                emit_byte_array("kStaleDriverManifestBytes", stale_driver_json),
                emit_byte_array("kStaleBuildManifestBytes", stale_build_json),
                "inline Span<const uint8_t> PackedFullBundle() noexcept {",
                "    return Span<const uint8_t>(kFullBundleBytes, sizeof(kFullBundleBytes) - 1u);",
                "}",
                "inline Span<const uint8_t> PackedMissingRequiredBundle() noexcept {",
                "    return Span<const uint8_t>(kMissingReqBundleBytes, sizeof(kMissingReqBundleBytes) - 1u);",
                "}",
                "inline Span<const uint8_t> PackedPatchRequiredBundle() noexcept {",
                "    return Span<const uint8_t>(kPatchReqBundleBytes, sizeof(kPatchReqBundleBytes) - 1u);",
                "}",
                "inline StringView PackedValidManifestJson() noexcept {",
                "    return StringView(reinterpret_cast<const char*>(kValidManifestBytes), sizeof(kValidManifestBytes) - 1u);",
                "}",
                "inline StringView PackedStaleDriverManifestJson() noexcept {",
                "    return StringView(reinterpret_cast<const char*>(kStaleDriverManifestBytes), sizeof(kStaleDriverManifestBytes) - 1u);",
                "}",
                "inline StringView PackedStaleBuildManifestJson() noexcept {",
                "    return StringView(reinterpret_cast<const char*>(kStaleBuildManifestBytes), sizeof(kStaleBuildManifestBytes) - 1u);",
                "}",
                "} // namespace nova::wire05_shader_prewarm",
                "",
            ])
            body = "\n".join(lines)
            if not hdr.exists() or hdr.read_text(encoding="utf-8") != body:
                hdr.write_text(body, encoding="utf-8", newline="\n")
            scan_own_cpp([hdr])

            summary["backends"][backend_key] = {
                "fullBundlePath": str(p_full),
                "fullBundleBytes": len(full_bytes),
                "fullBundleFileSha256": sha256_bytes(full_bytes),
                "fullBundleHeaderSha256": full_bytes[56:88].hex(),
                "missingBundleBytes": len(missing_bytes),
                "missingBundleSha256": sha256_bytes(missing_bytes),
                "patchBundleBytes": len(patch_bytes),
                "patchBundleSha256": sha256_bytes(patch_bytes),
                "validManifestPath": str(p_valid),
                "validManifestSha256": sha256_bytes(valid_json),
                "staleDriverManifestSha256": sha256_bytes(stale_driver_json),
                "staleBuildManifestSha256": sha256_bytes(stale_build_json),
                "totalVariants": valid_manifest["totalVariants"],
                "filteredOutCount": valid_manifest["filteredOutCount"],
            }

        save_json(self.run / "offline_packages.json", summary)
        print(
            f"[OFFLINE] compiled {len(products)} real Slang variants -> "
            f"gl={summary['backends']['webgl2']['fullBundleBytes']}B, "
            f"EXPORT-08 gate verified",
            flush=True,
        )
        return summary

    def build(self) -> Path:
        label = "web"
        build_dir = self.out / label
        cmake = [
            self.emcmake_exe,
            self.cmake_exe, "-G", "Ninja", "-S", HERE, "-B", build_dir, "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DPACKED_DIR={(self.out / 'packed').as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={Path(self.ninja_exe).as_posix()}",
        ]
        print("Building", label, flush=True)
        self.execute(label + "_configure", *cmake)
        self.execute(label + "_build", self.cmake_exe, "--build", build_dir, "--target", "wire05_shader_prewarm", "-j", "6")
        return build_dir / "bin"

    def audit(self) -> dict:
        label = "web"
        build_dir = self.out / label
        commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
        main_cmd = next(x["command"] for x in commands if Path(x["file"]).name.startswith("wire05_"))
        includes = [inc for inc in re.findall(r"-I\S+", main_cmd) if "backends/" not in inc]
        includes.append(f"-I{HERE.as_posix()}")
        probe = self.run / f"{label}_wire05_scene.cpp"
        probe.write_text('#include "wire05_scene.hpp"\n', encoding="utf-8", newline="\n")
        trace = self.execute(
            f"{label}_hdr_wire05_scene", self.empp_exe, *includes, *COMPILE_FLAGS, "-ffp-contract=off", "-H",
            "-fsyntax-only", probe
        )
        require(not FORBIDDEN_TRACE.search(trace), f"backend SDK leaked in wire05_scene.hpp ({label})")

        obj = next((build_dir / "CMakeFiles/wire05_shader_prewarm.dir").glob("wire05_*.cpp.o*"))
        symbols = self.execute(label + "_symbols", self.llvm_nm_exe, "-C", obj)
        require(not STL_CONTAINER_SYMBOL_PATTERN.search(symbols), f"STL symbol leaked in {label}")

        link_map = (build_dir / "gpu.map").read_text(errors="replace")
        for req_lib in ("libnova_shader_runtime.a", "libnova_rhi_webgl2.a"):
            require(req_lib in link_map, f"missing {req_lib} in {label} link map")

        binary = build_dir / "bin" / "wire05_shader_prewarm.wasm"
        return {"bytes": binary.stat().st_size, "sha256": digest(binary), "linkMapSha256": digest(build_dir / "gpu.map")}

    def run_browser(self, binary_dir: Path) -> dict:
        (binary_dir / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = RHI["ResultServer"](binary_dir)
        server.start()
        cmd = [
            str(self.chrome), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist",
            "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
            f"--user-data-dir={self.run / 'profile'}", f"http://127.0.0.1:{server.port}/",
        ]
        save_json(self.run / "chrome-command.json", cmd)
        try:
            with (self.run / "chrome.log").open("wb") as log_file:
                proc = subprocess.Popen(cmd, cwd=self.run, env=self.env, stdout=log_file, stderr=log_file)
                try:
                    require(server.event.wait(90), f"Chrome timeout: {server.requests}")
                finally:
                    if proc.poll() is None:
                        subprocess.run(
                            ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                            capture_output=True,
                            timeout=20,
                            env=self.env,
                        )
                    try:
                        proc.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=5)
        finally:
            server.stop()

        result = server.result
        save_json(self.run / "browser.json", result)
        artifacts = result.pop("artifacts", [])
        print("Browser summary:", {k: v for k, v in result.items() if k != "logs"}, flush=True)
        agent = str(result.get("agent", ""))
        m_chrome = re.search(r"Chrome/(\d+)\.", agent)
        chrome_major = int(m_chrome.group(1)) if m_chrome else 0
        renderer = str(result.get("renderer", ""))
        is_software = any(tok in renderer.lower() for tok in ("swiftshader", "basic render", "llvmpipe", "software"))
        require(
            not result.get("error")
            and result.get("exitCode") == 0
            and result.get("glError") == 0
            and not result.get("lost")
            and len(artifacts) == len(CAPTURE_NAMES)
            and chrome_major >= 158
            and "WebGL 2.0" in result.get("version", "")
            and "ANGLE" in renderer
            and not is_software
            and result.get("compileCalls", 0) >= 72
            and result.get("linkCalls") == 45
            and result.get("drawCalls") == 65,
            f"Chrome hardware/instrumentation gate failed: {result}",
        )
        gl_diags = parse_kv_lines(result["logs"], "gl_diag")
        require(len(gl_diags) == 2 and all(d.get("glErrors") == 0 for d in gl_diags),
                f"WebGL2 gl_diag failed: {gl_diags}")
        for i, blob in enumerate(artifacts):
            (self.run / f"gl{i}.rgba").write_bytes(base64.b64decode(blob, validate=True))
        result["glDiags"] = gl_diags
        return result

    def versions(self) -> dict:
        sys.path.insert(0, str(ROOT / "tools" / "shader_compiler"))
        from nova_shader.toolchain import Toolchain

        tc = Toolchain()
        ver: dict[str, str] = {
            "slang": tc.identity["versions"]["slangc"],
            "cross": tc.identity["versions"]["spirv-cross"],
            "val": tc.identity["versions"]["spirv-val"],
            "em++": self.execute("empp_version", self.empp_exe, "--version").splitlines()[0],
            "cmake": self.execute("cmake_version", self.cmake_exe, "--version").splitlines()[0],
            "ninja": self.execute("ninja_version", self.ninja_exe, "--version").splitlines()[0],
            "chrome": RHI["file_version"](self.chrome),
            "python": sys.version.split()[0],
            "pillow": Image.__version__,
            "sdk": tc.paths["spirv-val"].parent.parent.name,
        }
        nvidia_smi = shutil.which("nvidia-smi", path=self.env.get("PATH"))
        if nvidia_smi:
            ver["gpu"] = self.execute("gpu_version", nvidia_smi, "--query-gpu=name,driver_version", "--format=csv,noheader").splitlines()[0]
        else:
            ver["gpu"] = "unknown"
        require(parse_major_version(ver["chrome"]) >= 158, f"Chrome >= 158 required, got {ver['chrome']}")
        return ver


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--build-only", action="store_true", help="Run offline shader compile, CMake/Ninja build, and binary/header/STL audit without launching Chrome")
    args = parser.parse_args()
    out_dir = args.output.resolve()
    require(not out_dir.is_relative_to(ROOT), "--output must be outside the GameEngine repository")
    out_dir.mkdir(parents=True, exist_ok=True)

    own_sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    scan_own_cpp(own_sources)

    runner = Runner(out_dir)
    versions = runner.versions()
    packages = runner.generate_offline_packages()
    web_bin = runner.build()
    binaries = {"web": runner.audit()}
    if args.build_only:
        print(f"WIRE-05 BUILD-ONLY PASS | wasm={binaries['web']['bytes']}B sha256={binaries['web']['sha256'][:16]}..", flush=True)
        return

    print(f"Running Headless Chrome {versions['chrome']} WebGL2 ...", flush=True)
    gl_result = runner.run_browser(web_bin)
    gl_summary = verify_backend_records(gl_result["logs"], "webgl2", packages["backends"]["webgl2"]["fullBundleHeaderSha256"])
    gl_summary["renderer"] = gl_result["renderer"]
    gl_summary["version"] = gl_result["version"]
    gl_summary["compileCalls"] = gl_result["compileCalls"]
    gl_summary["linkCalls"] = gl_result["linkCalls"]
    gl_summary["drawCalls"] = gl_result["drawCalls"]
    gl_summary["glDiags"] = gl_result["glDiags"]

    gl_imgs: dict[str, Image.Image] = {}
    for i, name in enumerate(CAPTURE_NAMES):
        gl_imgs[name] = Image.frombytes("RGBA", (WIDTH, HEIGHT), (runner.run / f"gl{i}.rgba").read_bytes())
        gl_imgs[name].save(runner.run / f"gl-{name}.png")

    comparisons: dict[str, dict[str, int]] = {}
    for name in CAPTURE_NAMES[1:]:
        comparisons[f"gl_cold_vs_{name}"] = difference(gl_imgs["cold"], gl_imgs[name])
    for comp_name, metric in comparisons.items():
        require(
            metric["maxChannel"] <= MAX_CHANNEL and metric["pixels"] <= MAX_PIXELS,
            f"pixel diff exceeded threshold for {comp_name}: {metric}",
        )

    probes = {}
    for name in CAPTURE_NAMES:
        probes[f"gl_{name}"] = verify_pixel_probes(gl_imgs[name], f"gl-{name}")
        require(probes[f"gl_{name}"] == probes["gl_cold"],
                f"pixel probe parity mismatch on {name}")

    report = {
        "run": str(runner.run),
        "versions": versions,
        "packages": packages,
        "binaries": binaries,
        "webgl2": gl_summary,
        "comparisons": comparisons,
        "probes": probes["gl_cold"],
        "result": "PASS",
    }
    save_json(runner.run / "report.json", report)
    print(
        f"WIRE-05 PASS | "
        f"WebGL2 median cold={gl_summary['coldMedianFirstFrameUs']:.1f}us vs "
        f"warm={gl_summary['warmMedianFirstFrameUs']:.1f}us ({gl_summary['coldToWarmSpeedup']}x, "
        f"prep {gl_summary['coldMedianPrepUs']:.1f}us -> {gl_summary['warmMedianPrepUs']:.1f}us) | "
        f"pixelDiff=0 across all 5 captures",
        flush=True,
    )


if __name__ == "__main__":
    main()
