#!/usr/bin/env python3
"""P0-4 / G07 Emscripten WASM32 Verification Suite for Shader Runtime, v2 Package, & PipelineCache.

Run from GameEngine root with Python 3.11+:
    python -B tests/shader_runtime/verify.py

Temporary builds, shader fixtures, writable EM_CACHE, and logs are placed in
<temp>/nova-p0-shader-runtime/ (or --output, strictly outside the repository).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SHADER_DIR = ROOT / "engine" / "rendering" / "shader"
CORE_PIPELINE_CACHE = (
    ROOT / "engine" / "rendering" / "core" / "pipeline_cache.hpp",
    ROOT / "engine" / "rendering" / "core" / "pipeline_cache.cpp",
)
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-p0-shader-runtime"

OWN_FLAGS_RELEASE = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
OWN_FLAGS_SAN = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
PROBE_FLAGS = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
NODE_FLAGS = (
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sABORTING_MALLOC=0",
)

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan-1|opengl32|webgl|rmlui|"
    r"(?:lib)?d3d(?:9|11|12)(?:CreateDevice(?:AndSwapChain|Ex)?)?|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|"
    r"slang-compiler|spirv-cross|nova_(?:physics|script|ui|packaging))\b",
    re.I,
)

FORBIDDEN_STL_SRC = re.compile(
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|numeric_limits|is_\w+)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)

FORBIDDEN_STL_NM = re.compile(
    r"std::(?:__2::)?(?:vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<"
    r"|__cxa_throw|__gxx_personality|_ZTI|_ZTS"
)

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


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def check_shader_link_map(name: str, map_text: str) -> None:
    sys.path.insert(0, str(ROOT / "scripts"))
    try:
        from wasm_link_map import wasm_link_names
    finally:
        sys.path.pop(0)
    names = wasm_link_names(map_text)
    hit = FORBIDDEN_LINK.search(names)
    if hit:
        line = map_text.count("\n", 0, hit.start()) + 1
        raise RuntimeError(f"{name}: forbidden dependency in link map: {hit.group(0)} at line {line}")
    for expected_lib in ("libnova_shader_runtime.a", "libnova_rhi.a", "libnova_foundation.a"):
        require(expected_lib in names, f"{name}: link map missing required engine archive {expected_lib}")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def discover_dotnet_emscripten() -> dict[str, Path] | None:
    """Locate .NET Emscripten 3.1.x pack on Windows when emsdk is not in PATH."""
    if os.name != "nt":
        return None
    packs_root = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "dotnet" / "packs"
    if not packs_root.is_dir():
        return None
    sdk_dirs = sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64"), reverse=True)
    for sdk_dir in sdk_dirs:
        vers = sorted([p for p in sdk_dir.iterdir() if p.is_dir()], reverse=True)
        for ver_dir in vers:
            tools = ver_dir / "tools"
            em_dir = tools / "emscripten"
            bin_dir = tools / "bin"
            if (em_dir / "em++.bat").is_file() and (bin_dir / "llvm-nm.exe").is_file():
                base_name = sdk_dir.name.replace(".Sdk.", ".")
                cache_pack = packs_root / sdk_dir.name.replace(".Sdk.", ".Cache.") / ver_dir.name / "tools" / "emscripten" / "cache"
                py_pack = packs_root / sdk_dir.name.replace(".Sdk.", ".Python.") / ver_dir.name / "tools" / "python.exe"
                return {
                    "tools": tools,
                    "emscripten": em_dir,
                    "bin": bin_dir,
                    "cache": cache_pack,
                    "python": py_pack,
                    "pack": Path(base_name),
                }
    return None


def short_sdk_path(path: Path) -> Path:
    # Keep paths to SDK sources short enough for emcc's Windows response files.
    import ctypes

    buf = ctypes.create_unicode_buffer(32768)
    size = ctypes.windll.kernel32.GetShortPathNameW(str(path), buf, len(buf))
    return Path(buf.value) if 0 < size < len(buf) else path


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    existing_parts = [p for p in env.get("PATH", "").split(os.pathsep) if p]
    prepend_parts: list[str] = []
    seed_cache: Path | None = None
    em_cache = out / "em_cache"

    tc_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_raw:
        tc_root = Path(tc_raw)
        if tc_root.is_dir():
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
            if em_cfg.is_file() and not env.get("EM_CONFIG"):
                env["EM_CONFIG"] = str(em_cfg)
            sc = tc_root / "emsdk" / "install" / "emscripten" / "cache"
            if sc.is_dir():
                seed_cache = sc

    # Fallback to .NET Emscripten pack if em++ not already discoverable
    has_empp = bool(shutil.which("em++", path=os.pathsep.join([*prepend_parts, *existing_parts])))
    if not has_empp:
        dotnet_em = discover_dotnet_emscripten()
        if dotnet_em is not None:
            for key in ("tools", "emscripten", "bin"):
                dotnet_em[key] = short_sdk_path(dotnet_em[key])
            # Emscripten 3.1.x builds missing sanitizer libraries using relpath()
            # between SDK and cache. Windows does not support cross-drive relpath.
            sdk_drive = dotnet_em["tools"].drive.lower()
            if out.drive.lower() != sdk_drive:
                temp = Path(tempfile.gettempdir()).resolve()
                require(temp.drive.lower() == sdk_drive, "set TEMP to a writable directory on the SDK drive")
                cache_id = sha256_bytes(os.fsencode(out))[:10]
                em_cache = temp / f"nsr-{cache_id}"
                require(not em_cache.resolve().is_relative_to(ROOT), "EM_CACHE must be outside repository")
            prepend_parts.extend([str(dotnet_em["emscripten"]), str(dotnet_em["bin"])])
            node_exe = shutil.which("node", path=os.pathsep.join(existing_parts)) or r"C:\Program Files\nodejs\node.exe"
            cfg_path = out / "em_config"
            cfg_path.write_text(
                f"LLVM_ROOT = r'{dotnet_em['bin']}'\n"
                f"BINARYEN_ROOT = r'{dotnet_em['tools']}'\n"
                f"EMSCRIPTEN_ROOT = r'{dotnet_em['emscripten']}'\n"
                f"NODE_JS = r'{node_exe}'\n",
                encoding="ascii",
                newline="\n",
            )
            env["EM_CONFIG"] = str(cfg_path)
            if dotnet_em["python"].is_file():
                env["EMSDK_PYTHON"] = str(dotnet_em["python"])
            if dotnet_em["cache"].is_dir():
                seed_cache = dotnet_em["cache"]

    seen = set()
    deduped = []
    for entry in [*prepend_parts, *existing_parts]:
        key = os.path.normcase(os.path.normpath(entry))
        if key not in seen:
            seen.add(key)
            deduped.append(entry)
    env["PATH"] = os.pathsep.join(deduped)

    # Always use a writable out-of-tree EM_CACHE so ASan/UBSan/LSan sysroot libs can compile cleanly.
    em_cache.mkdir(parents=True, exist_ok=True)
    inherited_cache = env.get("EM_CACHE", "").strip()
    if inherited_cache and Path(inherited_cache).is_dir():
        seed_cache = Path(inherited_cache)
    if seed_cache is not None and seed_cache.resolve() != em_cache.resolve():
        if not (em_cache / "sysroot_install.stamp").is_file() and not (em_cache / "sysroot").is_dir():
            for item_name in ("sysroot", "symbol_lists", "sanity.txt", "sysroot_install.stamp"):
                src_item = seed_cache / item_name
                dst_item = em_cache / item_name
                if src_item.is_dir():
                    shutil.copytree(src_item, dst_item, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock"))
                elif src_item.is_file():
                    shutil.copy2(src_item, dst_item)
    tmp_dir = out / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)
    env.pop("EM_FROZEN_CACHE", None)
    env["EMCC_CORES"] = "2"
    env.setdefault("BINARYEN_CORES", "2")
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(tmp_dir)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def which_tool(name: str, env: dict[str, str]) -> str | None:
    return shutil.which(name, path=env.get("PATH"))


def invoke(
    log_dir: Path,
    label: str,
    *args,
    cwd: Path | None = None,
    check: bool = True,
    expected_code: int = 0,
    timeout: int = 900,
    env: dict[str, str] | None = None,
):
    log_dir.mkdir(parents=True, exist_ok=True)
    first = str(args[0])
    exe = first if Path(first).is_file() else (which_tool(first, env or os.environ) or first)
    cmd = [exe, *[str(a) for a in args[1:]]]
    if os.name == "nt" and exe.lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=str(cwd or log_dir),
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    (log_dir / f"{label}.log").write_text(
        f"$ {subprocess.list2cmdline(cmd)}\nexit={res.returncode} elapsed={elapsed:.3f}s\n"
        f"--- STDOUT ---\n{res.stdout}\n--- STDERR ---\n{res.stderr}\n",
        encoding="utf-8",
        newline="\n",
    )
    if check and res.returncode != expected_code:
        raise RuntimeError(
            f"[{label}] expected exit {expected_code}, got {res.returncode}: {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2000:]}\nSTDERR:\n{res.stderr[-2000:]}"
        )
    return res, elapsed


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def check_stl_purity() -> list[str]:
    for bad_sample in ("#include <vector>", "std::string name;", "std::unordered_map<int, int> m;"):
        require(FORBIDDEN_STL_SRC.search(bad_sample) is not None, f"STL regex self-check missed: {bad_sample}")

    sources = sorted([
        *SHADER_DIR.glob("*.hpp"),
        *SHADER_DIR.glob("*.cpp"),
        *CORE_PIPELINE_CACHE,
        *HERE.glob("*.hpp"),
        *HERE.glob("*.cpp"),
    ])
    require(len(sources) >= 14, f"expected >= 14 C++ sources across shader, pipeline_cache & tests, found {len(sources)}")
    rel_names = []
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        rel = src.relative_to(ROOT).as_posix()
        require(hit is None, f"ADR-0012 STL violation in {rel}: {hit.group(0) if hit else ''}")
        rel_names.append(rel)
    return rel_names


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

    digest = hashlib.sha256(buf).digest()
    buf[56:88] = digest
    return bytes(buf)


def export_g06_samples(out: Path, env: dict[str, str]) -> Path:
    """Export reproducible G06 v2 + NVSH v1 positive & negative samples out-of-tree."""
    g06_dir = out / "g06_samples"
    if g06_dir.exists():
        shutil.rmtree(g06_dir)
    g06_dir.mkdir(parents=True, exist_ok=True)
    invoke(
        out / "logs",
        "g06_export_samples",
        sys.executable,
        "-B",
        ROOT / "tools" / "shader_compiler" / "compile.py",
        "--output",
        g06_dir,
        "export-samples",
        cwd=ROOT,
        env=env,
    )
    require((g06_dir / "samples_manifest.json").is_file(), "G06 export-samples did not produce samples_manifest.json")
    return g06_dir


def generate_offline_artifacts(out: Path, g06_dir: Path, require_live_sdk: bool) -> dict:
    """Invoke REAL tools/shader_compiler (if SDK present) or G06 exported samples + prewarm.py."""
    sys.path.insert(0, str(ROOT / "tools" / "shader_compiler"))
    sys.path.insert(0, str(ROOT / "tools" / "project_builder"))
    from nova_shader.compiler import Compiler, load_variant
    from nova_shader.nvsh import NvshBundle, parse_nvsh_v1
    from nova_shader.request import Request
    from nova_shader.toolchain import ShaderError
    from nova_builder.prewarm import build_pso_prewarm_table
    from nova_builder.manifest import canonical_json_bytes
    from nova_builder.prewarm_v2 import build_default_builtin_prewarm_v2
    from nova_builder.profiles import ResolveError

    shader_out = out / "offline_shaders"
    if shader_out.exists():
        shutil.rmtree(shader_out)
    shader_out.mkdir(parents=True, exist_ok=True)

    vk_entries: list[dict] = []
    gl_entries: list[dict] = []
    multi_entries: list[dict] = []
    prewarm_variants: list[dict] = []
    required_keys: list[str] = []
    live_slang_sdk = False
    toolchain_versions: dict[str, str] = {}
    compiled_products = 0

    try:
        compiler = Compiler(shader_out, root=ROOT)
        base = "tools/shader_compiler/fixtures/"
        specs = [
            ("sprite_vs_direct", Request("sprite", base + "sprite.slang", "vertexMain", "vertex"), "bootstrap"),
            ("sprite_fs_direct", Request("sprite", base + "sprite.slang", "fragmentMain", "fragment"), "bootstrap"),
            ("sdf_text_vs", Request("sdf_text", base + "sdf_text.slang", "vertexMain", "vertex"), "bootstrap"),
            ("sdf_text_fs", Request("sdf_text", base + "sdf_text.slang", "fragmentMain", "fragment"), "bootstrap"),
            ("rmlui_vs", Request("rmlui", base + "rmlui.slang", "vertexMain", "vertex"), "scene"),
            ("rmlui_fs", Request("rmlui", base + "rmlui.slang", "fragmentMain", "fragment"), "scene"),
            ("sprite_vs_fbo", Request("sprite", base + "sprite.slang", "vertexMain", "vertex", surface="fbo"), "scene"),
            ("sprite_fs_bright2", Request("sprite", base + "sprite.slang", "fragmentMain", "fragment", ("BRIGHT=2",)), "optional"),
            ("compute_sim", Request("compute", base + "compute.slang", "computeMain", "compute", profiles=("spirv13",)), "optional"),
        ]
        products = compiler.build([req for _, req, _ in specs], replace=True)
        require(len(products) == len(specs), f"expected {len(specs)} compiled shader products, got {len(products)}")
        live_slang_sdk = True
        toolchain_versions = dict(compiler.tools.identity["versions"])
        compiled_products = len(products)

        for (_alias, _req, tier), product in zip(specs, products, strict=True):
            verified = load_variant(
                shader_out,
                product.record["shaderId"],
                product.record["variantKey"],
                expected_reflection=product.record["reflectionSha256"],
                root=ROOT,
            )
            refl = verified.reflection
            surface = refl["request"]["surface"]
            vattr_count = len(refl["vertexLayout"]["attributes"])
            ubo_count = sum(1 for g in refl["groups"] for e in g["entries"] if e["type"] == "UniformBuffer")
            sampler_slots = sum(1 for g in refl["groups"] for e in g["entries"] if e["type"] == "SampledTexture")
            orient_str = "fbo" if surface == "fbo" else "default_fb"
            defines_list = [f"{k}={v}" for k, v in sorted(refl["request"]["defines"].items())]

            vk_item = {
                "shaderId": verified.record["shaderId"],
                "variantKey": verified.record["variantIdentities"]["Vulkan"],
                "entryPoint": refl["entry"],
                "stage": refl["stage"],
                "targetBackend": "Vulkan",
                "payloadFormat": "Spirv13",
                "surface": surface,
                "compiled": True,
                "fixupClipspace": False,
                "flipVertY": False,
                "samplerSlots": sampler_slots,
                "uniformBlockCount": ubo_count,
                "vertexAttributeCount": vattr_count,
                "payload": verified.spirv,
                "reflectionSha256": verified.record["reflectionSha256"],
                "layoutSha256": verified.record["layoutSha256"],
                "uniformBlocks": (),
                "combinedSamplers": (),
            }
            multi_entries.append(vk_item)
            if refl["stage"] != "compute":
                vk_entries.append(vk_item)
                prewarm_variants.append({
                    "variantKey": vk_item["variantKey"],
                    "shaderHash": verified.record["inputDigest"],
                    "defines": defines_list,
                    "layout": verified.record["layoutSha256"],
                    "passRtFormats": ["RGBA8_UNORM"],
                    "vertexLayout": "pos3_uv2_col4" if vattr_count else "none",
                    "backend": "Vulkan",
                    "compilerVersion": compiler.tools.identity["versions"]["slangc"],
                    "outputOrientation": orient_str,
                    "samplerSlots": sampler_slots,
                    "binaryHash": verified.record["spirvSha256"],
                    "tier": tier,
                    "compiled": True,
                })
                if tier == "bootstrap":
                    required_keys.append(vk_item["variantKey"])

            if verified.es is not None:
                remap = refl["backendBindingRemap"]
                gl_item = {
                    "shaderId": verified.record["shaderId"],
                    "variantKey": verified.record["variantIdentities"]["WebGL2"],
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
                multi_entries.append(gl_item)
                prewarm_variants.append({
                    "variantKey": gl_item["variantKey"],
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
    except ShaderError as exc:
        if require_live_sdk or exc.code != "toolchain" or compiled_products:
            raise
        # Live slangc/Vulkan SDK absent on host: build deterministic v1 regression inputs from G06's
        # verified positive NVSH v1 samples (android/Vulkan + web/WebGL2) while recording live_slang_sdk=False.
        toolchain_versions = {"mode": "g06_samples_fallback", "reason": str(exc)}
        vk_nvsh = parse_nvsh_v1((g06_dir / "positive/shaders/android/Vulkan/shaders.nvsh").read_bytes())
        gl_nvsh = parse_nvsh_v1((g06_dir / "positive/shaders/web/WebGL2/shaders.nvsh").read_bytes())
        # Use semantic fixture identities. G06 serializes entries in digest order.
        tiers = {
            ("quad2d.v", "Direct"): "bootstrap", ("quad2d.f", "Direct"): "bootstrap",
            ("mesh2d.v", "Direct"): "bootstrap", ("mesh2d.f", "Direct"): "bootstrap",
            ("tint.v", "Direct"): "scene", ("tint.f", "Direct"): "scene",
            ("quad2d.v", "OffscreenFbo"): "scene", ("tint.v", "OffscreenFbo"): "optional",
        }

        def convert_entries(parsed_bundle: NvshBundle, backend_name: str, fmt_name: str) -> list[dict]:
            out_list = []
            for e in parsed_bundle.entries:
                tier = tiers.get((e.shader_id, e.surface_kind))
                if tier is None:
                    continue
                require(e.target_backend == backend_name and e.payload_format == fmt_name and e.compiled,
                        f"invalid G06 sample {e.shader_id} for {backend_name}")
                surf = "fbo" if e.surface_kind == "OffscreenFbo" else "direct"
                item = {
                    "shaderId": e.shader_id,
                    "variantKey": e.variant_key,
                    "entryPoint": e.entry_point,
                    "stage": e.stage,
                    "targetBackend": backend_name,
                    "payloadFormat": fmt_name,
                    "surface": surf,
                    "compiled": True,
                    "fixupClipspace": e.fixup_clipspace,
                    "flipVertY": e.flip_vert_y,
                    "samplerSlots": e.sampler_slot_count,
                    "uniformBlockCount": e.uniform_block_count,
                    "vertexAttributeCount": e.vertex_attribute_count,
                    "payload": e.payload,
                    "reflectionSha256": e.reflection_sha256,
                    "layoutSha256": e.layout_sha256,
                    "uniformBlocks": [
                        {"group": u.group, "binding": u.binding, "uniformBlock": u.uniform_block_index, "block": u.block_name}
                        for u in e.uniform_blocks
                    ],
                    "combinedSamplers": [
                        {"image": [s.image_group, s.image_binding], "sampler": [s.sampler_group, s.sampler_binding], "textureUnit": s.texture_unit, "uniform": s.uniform_name}
                        for s in e.combined_samplers
                    ],
                }
                out_list.append(item)
                multi_entries.append(item)
                prewarm_variants.append({
                    "variantKey": item["variantKey"],
                    "shaderHash": e.payload_sha256,
                    "defines": [],
                    "layout": e.layout_sha256,
                    "passRtFormats": ["RGBA8_UNORM"],
                    "vertexLayout": "pos3_uv2_col4" if item["vertexAttributeCount"] else "none",
                    "backend": backend_name,
                    "compilerVersion": "g06-sample-v2",
                    "outputOrientation": "fbo" if surf == "fbo" else "default_fb",
                    "samplerSlots": item["samplerSlots"],
                    "binaryHash": e.payload_sha256,
                    "tier": tier,
                    "compiled": True,
                })
                if backend_name == "Vulkan" and tier == "bootstrap":
                    required_keys.append(item["variantKey"])
            require(len(out_list) == len(tiers), f"incomplete G06 regression fixtures for {backend_name}")
            return out_list

        vk_entries = convert_entries(vk_nvsh, "Vulkan", "Spirv13")
        gl_entries = convert_entries(gl_nvsh, "WebGL2", "GlslEs300")
        compiled_products = len(vk_entries) + len(gl_entries)

    project_cfg = {
        "gpuVendorId": 0x10DE,
        "deviceId": 0x2684,
        "driverVersion": "560.94",
        "requiredShaderVariants": required_keys,
        "shaderVariants": prewarm_variants,
    }

    bad_cfg = dict(project_cfg, requiredShaderVariants=[*required_keys, "uncompiled_gate_probe"])
    try:
        build_pso_prewarm_table(project_config=bad_cfg, target="android", gpu_backend="Vulkan", build_id="p0-shader-01")
    except ResolveError as exc:
        require(exc.code == "uncompiled_shader_variant", f"unexpected ResolveError code: {exc.code}")
    else:
        raise RuntimeError("prewarm.py failed to block missing required shader variant")

    vk_manifest_obj = build_pso_prewarm_table(
        project_config=project_cfg,
        target="android",
        gpu_backend="Vulkan",
        build_id="p0-shader-runtime-20261215",
        engine_cache_version=1,
    )
    gl_manifest_obj = build_pso_prewarm_table(
        project_config=dict(project_cfg, requiredShaderVariants=[
            v["variantKey"] for v in prewarm_variants if v["backend"] == "WebGL2" and v["tier"] == "bootstrap"]),
        target="web",
        gpu_backend="WebGL2",
        build_id="p0-shader-runtime-20261215",
        engine_cache_version=1,
    )

    artifacts_dir = out / "packed_artifacts"
    artifacts_dir.mkdir(parents=True, exist_ok=True)
    vk_bundle_bytes = pack_nvsh_bundle("Vulkan", vk_entries)
    gl_bundle_bytes = pack_nvsh_bundle("WebGL2", gl_entries)
    multi_bundle_bytes = pack_nvsh_bundle("Auto", multi_entries)

    vk_bundle_path = artifacts_dir / "shaders_vulkan.nvsh"
    gl_bundle_path = artifacts_dir / "shaders_webgl2.nvsh"
    multi_bundle_path = artifacts_dir / "shaders_multi.nvsh"
    vk_manifest_path = artifacts_dir / "pso_prewarm_vulkan.json"
    gl_manifest_path = artifacts_dir / "pso_prewarm_webgl2.json"

    vk_bundle_path.write_bytes(vk_bundle_bytes)
    gl_bundle_path.write_bytes(gl_bundle_bytes)
    multi_bundle_path.write_bytes(multi_bundle_bytes)
    vk_manifest_path.write_text(json.dumps(vk_manifest_obj, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    gl_manifest_path.write_text(json.dumps(gl_manifest_obj, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")

    # Exercise the same producer as a Web export, independently of G06's synthetic sample families.
    builtin, bundles = build_default_builtin_prewarm_v2(
        target="web", backend_type="WebGL2", build_id="shader-runtime-web",
    )
    builtin_dir = artifacts_dir / "shaders" / "web" / "WebGL2"
    builtin_dir.mkdir(parents=True, exist_ok=True)
    builtin_json = canonical_json_bytes(builtin)
    builtin_nvsh = bundles["shaders/web/WebGL2/builtin_runtime2d.nvsh"]
    (builtin_dir / "pso_prewarm.json").write_bytes(builtin_json)
    (builtin_dir / "builtin_runtime2d.nvsh").write_bytes(builtin_nvsh)

    print(
        f"[OFFLINE] live_slang_sdk={live_slang_sdk} products={compiled_products} -> "
        f"vk={len(vk_entries)} ({len(vk_bundle_bytes)} B), "
        f"gl={len(gl_entries)} ({len(gl_bundle_bytes)} B), "
        f"multi={len(multi_entries)} ({len(multi_bundle_bytes)} B), g06_samples={g06_dir}",
        flush=True,
    )
    return {
        "live_slang_sdk": live_slang_sdk,
        "toolchain_versions": toolchain_versions,
        "compiled_products": compiled_products,
        "vulkan_variants": len(vk_entries),
        "webgl2_variants": len(gl_entries),
        "multi_variants": len(multi_entries),
        "paths": {
            "vulkan_bundle": str(vk_bundle_path),
            "webgl2_bundle": str(gl_bundle_path),
            "multi_bundle": str(multi_bundle_path),
            "vulkan_manifest": str(vk_manifest_path),
            "webgl2_manifest": str(gl_manifest_path),
            "g06_samples_dir": str(g06_dir),
            "web_builtin_dir": str(builtin_dir),
        },
        "sha256": {
            "vulkan_bundle": sha256_bytes(vk_bundle_bytes),
            "webgl2_bundle": sha256_bytes(gl_bundle_bytes),
            "multi_bundle": sha256_bytes(multi_bundle_bytes),
            "web_builtin_manifest": sha256_bytes(builtin_json),
            "web_builtin_bundle": sha256_bytes(builtin_nvsh),
            "vulkan_manifest": sha256_bytes(vk_manifest_path.read_bytes()),
            "webgl2_manifest": sha256_bytes(gl_manifest_path.read_bytes()),
        },
        "bytes": {
            "vulkan_bundle": len(vk_bundle_bytes),
            "webgl2_bundle": len(gl_bundle_bytes),
            "multi_bundle": len(multi_bundle_bytes),
        },
    }


def run_sanitizer_selfcheck(out: Path, env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    if probe_dir.exists():
        shutil.rmtree(probe_dir)
    probe_dir.mkdir(parents=True, exist_ok=True)
    results: dict = {}

    target = "emscripten_wasm32"
    results[target] = {}
    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        san_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_bin = probe_dir / f"{target}_{mode}_defect.js"
        comp, _ = invoke(
            probe_dir,
            f"compile_{target}_{mode}_defect",
            "em++",
            *PROBE_FLAGS,
            *san_flags,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_bin,
            check=False,
            env=env,
        )
        if comp.returncode != 0:
            err = (comp.stderr or comp.stdout).strip()
            raise RuntimeError(f"Unexpected compile failure for {target} {mode}:\n{err}")

        run_def, _ = invoke(probe_dir, f"run_{target}_{mode}_defect", "node", defect_bin, check=False, env=env)
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"[SAN-CHECK] {target} {mode} failed to catch defect (exit={run_def.returncode}):\n{combined}",
        )

        clean_bin = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            f"compile_{target}_{mode}_clean",
            "em++",
            *PROBE_FLAGS,
            *san_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_bin,
            env=env,
        )
        run_clean, _ = invoke(probe_dir, f"run_{target}_{mode}_clean", "node", clean_bin, env=env)
        diag = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit": run_def.returncode,
            "clean_exit": run_clean.returncode,
            "diagnostic": diag,
        }
        print(f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_def.returncode}, clean_exit=0)", flush=True)

    leak_bin = probe_dir / "emscripten_wasm32_lsan_defect.js"
    invoke(
        probe_dir,
        "compile_emscripten_wasm32_lsan_defect",
        "em++",
        *PROBE_FLAGS,
        "-fsanitize=address",
        "-fno-sanitize-recover=all",
        "-g",
        "-Wno-limited-postlink-optimizations",
        "-DNOVA_CHECK_LEAK",
        HERE / "sanitizer_probe.cpp",
        *NODE_FLAGS,
        "-o",
        leak_bin,
        env=env,
    )
    run_leak, _ = invoke(probe_dir, "run_emscripten_wasm32_lsan_defect", "node", leak_bin, check=False, env=env)
    leak_text = run_leak.stdout + "\n" + run_leak.stderr
    require(
        run_leak.returncode != 0 and "LeakSanitizer: detected memory leaks" in leak_text,
        f"[SAN-CHECK] emscripten_wasm32 lsan failed to catch 128B leak (exit={run_leak.returncode}):\n{leak_text}",
    )
    diag = next(
        (ln.strip() for ln in leak_text.splitlines() if "LeakSanitizer: detected memory leaks" in ln),
        "LeakSanitizer: detected memory leaks",
    )
    results[target]["leak"] = {"status": "LIVE", "defect_exit": run_leak.returncode, "diagnostic": diag}
    print(f"[SAN-CHECK] emscripten_wasm32 leak (LSan): LIVE (defect_exit={run_leak.returncode})", flush=True)
    return results


def build_config_direct_empp(out: Path, name: str, sanitizer: str, env: dict[str, str]) -> dict:
    """Direct em++ + emar build fallback when cmake/ninja are absent on host."""
    bdir = out / f"build_{name}"
    if bdir.exists():
        shutil.rmtree(bdir)
    bdir.mkdir(parents=True, exist_ok=True)
    obj_dir = bdir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / name

    base_flags = list(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    san_compile = [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-fno-omit-frame-pointer", "-Wno-limited-postlink-optimizations"] if sanitizer else []
    san_link = [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"] if sanitizer else ["-sSTACK_OVERFLOW_CHECK=2"]
    opt_link = ["-O1"] if sanitizer else ["-O2"]
    inc_flags = [
        f"-I{ROOT / 'engine' / 'foundation'}",
        f"-I{ROOT / 'engine' / 'rendering'}",
        f"-I{ROOT / 'engine' / 'rendering' / 'rhi'}",
    ]

    foundation_srcs = [ROOT / "engine/foundation/nova_foundation.cpp"]
    rhi_srcs = [
        ROOT / "engine/rendering/rhi/device/rhi_types.cpp",
        ROOT / "engine/rendering/rhi/device/device_base.cpp",
        ROOT / "engine/rendering/rhi/device/release_owner.cpp",
        ROOT / "engine/rendering/rhi/resources/format.cpp",
        ROOT / "engine/rendering/rhi/resources/descriptors.cpp",
        ROOT / "engine/rendering/rhi/resources/upload_ring.cpp",
        ROOT / "engine/rendering/rhi/resources/deferred_deletion.cpp",
        ROOT / "engine/rendering/rhi/binding/binding.cpp",
        ROOT / "engine/rendering/rhi/binding/pipeline.cpp",
        ROOT / "engine/rendering/rhi/binding/pipeline_cache.cpp",
        ROOT / "engine/rendering/rhi/commands/command_stream.cpp",
        ROOT / "engine/rendering/rhi/commands/command_encoder.cpp",
        ROOT / "engine/rendering/rhi/sync/tracker.cpp",
        ROOT / "engine/rendering/rhi/sync/barrier_compiler.cpp",
        ROOT / "engine/rendering/rhi/backends/null/null_device.cpp",
    ]
    shader_srcs = [
        ROOT / "engine/rendering/shader/shader_digest.cpp",
        ROOT / "engine/rendering/shader/shader_artifact.cpp",
        ROOT / "engine/rendering/shader/warmup_manifest.cpp",
        ROOT / "engine/rendering/shader/shader_package.cpp",
        ROOT / "engine/rendering/shader/material_binding.cpp",
        ROOT / "engine/rendering/shader/shader_runtime.cpp",
    ]
    extra_test_srcs = [
        ROOT / "engine/rendering/core/pipeline_cache.cpp",
        HERE / "test_shader_runtime.cpp",
    ]
    probe_src = HERE / "purity_probe.cpp"

    def compile_group(prefix: str, srcs: list[Path]) -> list[Path]:
        objs: list[Path] = []
        for src in srcs:
            obj = obj_dir / f"{prefix}_{src.stem}.o"
            invoke(log_dir, f"cc_{prefix}_{src.stem}", "em++", *base_flags, *san_compile, *inc_flags, "-c", src, "-o", obj, env=env)
            objs.append(obj)
        return objs

    f_objs = compile_group("found", foundation_srcs)
    r_objs = compile_group("rhi", rhi_srcs)
    s_objs = compile_group("shader", shader_srcs)
    t_objs = compile_group("test", extra_test_srcs)
    p_objs = compile_group("probe", [probe_src])

    def archive_group(ar_name: str, objs: list[Path]) -> Path:
        ar_path = bdir / ar_name
        invoke(log_dir, f"ar_{ar_path.stem}", "emar", "rcs", ar_path, *objs, env=env)
        syms, _ = invoke(log_dir, f"{ar_path.stem}_llvm_nm", "llvm-nm", "-C", ar_path, env=env)
        require(not FORBIDDEN_STL_NM.search(syms.stdout), f"{name}: STL/RTTI/exc symbol leaked into {ar_name}")
        return ar_path

    lib_found = archive_group("libnova_foundation.a", f_objs)
    lib_rhi = archive_group("libnova_rhi.a", r_objs)
    lib_shader = archive_group("libnova_shader_runtime.a", s_objs)

    link_common = [
        *opt_link,
        *san_link,
        "-sENVIRONMENT=node",
        "-sNODERAWFS=1",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sALLOW_MEMORY_GROWTH=1",
        "-sINITIAL_MEMORY=67108864",
        "-sMAXIMUM_MEMORY=268435456",
        "-sABORTING_MALLOC=0",
    ]
    invoke(
        log_dir,
        "link_tests",
        "em++",
        *t_objs,
        lib_shader,
        lib_rhi,
        lib_found,
        *link_common,
        f"-Wl,-Map={(bdir / 'shader_runtime_tests.map').as_posix()}",
        "-o",
        bdir / "shader_runtime_tests.js",
        env=env,
    )
    invoke(
        log_dir,
        "link_probe",
        "em++",
        *p_objs,
        lib_shader,
        lib_rhi,
        lib_found,
        *link_common,
        f"-Wl,-Map={(bdir / 'shader_runtime_purity_probe.map').as_posix()}",
        "-o",
        bdir / "shader_runtime_purity_probe.js",
        env=env,
    )

    invoke(log_dir, "run_purity_probe", "node", bdir / "shader_runtime_purity_probe.js", env=env)
    map_text = (bdir / "shader_runtime_tests.map").read_text(encoding="utf-8", errors="replace")
    check_shader_link_map(name, map_text)

    checked_tus = len(s_objs) + len(t_objs) + len(p_objs)
    print(f"[BUILD] {name} (direct-em++): OK ({checked_tus} shader/test TUs, purity probe, maps, archives, llvm-nm verified)", flush=True)
    return {"dir": bdir, "wasm": True, "sanitizer": sanitizer, "checked_tus": checked_tus, "builder": "direct_empp"}


def build_config(out: Path, name: str, sanitizer: str, env: dict[str, str]) -> dict:
    has_cmake = bool(which_tool("cmake", env)) and bool(which_tool("ninja", env)) and bool(which_tool("emcmake", env))
    if not has_cmake:
        return build_config_direct_empp(out, name, sanitizer, env)

    bdir = out / f"build_{name}"
    if bdir.exists():
        shutil.rmtree(bdir)
    bdir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / name

    cmake_cmd = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        bdir,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

    invoke(log_dir, "configure", *cmake_cmd, cwd=bdir, env=env)
    invoke(log_dir, "build", "cmake", "--build", bdir, "--parallel", "4", cwd=bdir, env=env)

    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    checked_tus = 0
    for row in db:
        fpath = Path(row["file"]).resolve()
        if fpath.is_relative_to(SHADER_DIR.resolve()) or fpath.is_relative_to(HERE.resolve()) or fpath in CORE_PIPELINE_CACHE:
            tokens = set(row["command"].split())
            missing = expected_flags - tokens
            require(not missing, f"{name}: missing compile flags {missing} on {fpath.name}")
            checked_tus += 1
    require(checked_tus >= 9, f"{name}: expected >= 9 shader/cache/test TUs in compile_commands, found {checked_tus}")

    invoke(log_dir, "run_purity_probe", "node", bdir / "shader_runtime_purity_probe.js", env=env)

    map_text = (bdir / "shader_runtime_tests.map").read_text(encoding="utf-8", errors="replace")
    check_shader_link_map(name, map_text)

    for lib_rel in ("libnova_foundation.a", "rhi/libnova_rhi.a", "shader/libnova_shader_runtime.a"):
        lib_path = bdir / lib_rel
        require(lib_path.is_file(), f"{name}: missing built archive {lib_path}")
        syms, _ = invoke(log_dir, Path(lib_rel).stem + "_llvm_nm", "llvm-nm", "-C", lib_path, env=env)
        require(not FORBIDDEN_STL_NM.search(syms.stdout), f"{name}: STL/RTTI/exc symbol leaked into {lib_rel}")

    print(f"[BUILD] {name} (cmake+ninja): OK ({checked_tus} TUs, purity probe, maps, archives, llvm-nm symbols verified)", flush=True)
    return {"dir": bdir, "wasm": True, "sanitizer": sanitizer, "checked_tus": checked_tus, "builder": "cmake_ninja"}


def exe_cmd(info: dict, offline: dict) -> list:
    bdir = info["dir"]
    p = offline["paths"]
    return [
        "node",
        bdir / "shader_runtime_tests.js",
        "--vulkan-bundle",
        p["vulkan_bundle"],
        "--webgl2-bundle",
        p["webgl2_bundle"],
        "--multi-bundle",
        p["multi_bundle"],
        "--vulkan-manifest",
        p["vulkan_manifest"],
        "--webgl2-manifest",
        p["webgl2_manifest"],
        "--g06-samples-dir",
        p["g06_samples_dir"],
        "--web-builtin-dir",
        p["web_builtin_dir"],
    ]


def run_suite(out: Path, builds: dict, offline: dict, env: dict[str, str]) -> dict:
    log_dir = out / "logs" / "runs"
    baseline_bytes: bytes | None = None
    baseline_sha: str | None = None
    baseline_digest: str | None = None
    run_reports: dict = {}

    required_prefixes = (
        "SHADER-S1 PASS ",
        "SHADER-S2 PASS ",
        "SHADER-S3 PASS ",
        "SHADER-S4 PASS ",
        "SHADER-S5 PASS ",
        "SHADER-S6 PASS ",
        "SHADER-S7 PASS ",
        "SHADER-S8 PASS ",
        "SHADER-S9 PASS ",
        "SHADER_SUMMARY ",
    )

    for cfg_name, info in builds.items():
        res, elapsed = invoke(log_dir, f"run_{cfg_name}", *exe_cmd(info, offline), env=env)
        norm_text = res.stdout.replace("\r\n", "\n").replace("\r", "\n").strip() + "\n"
        norm_bytes = norm_text.encode("utf-8")
        out_sha = sha256_bytes(norm_bytes)
        lines = norm_text.strip().splitlines()
        require(len(lines) == len(required_prefixes), f"{cfg_name}: expected {len(required_prefixes)} deterministic output lines, got {len(lines)}:\n{norm_text}")
        for idx, prefix in enumerate(required_prefixes):
            require(lines[idx].startswith(prefix), f"{cfg_name}: line {idx} mismatch: {lines[idx]}")

        summary_kv = parse_kv(lines[-1])
        require(
            summary_kv.get("status") == "PASS"
            and summary_kv.get("failures") == "0"
            and summary_kv.get("leaks") == "0",
            f"{cfg_name}: summary failure: {summary_kv}",
        )

        if baseline_bytes is None:
            baseline_bytes = norm_bytes
            baseline_sha = out_sha
            baseline_digest = summary_kv["digest"]
        else:
            require(
                norm_bytes == baseline_bytes and out_sha == baseline_sha,
                f"Cross-target byte-for-byte parity mismatch in {cfg_name}!\n"
                f"Expected sha={baseline_sha}\nGot sha={out_sha}\n"
                f"--- BASELINE ---\n{baseline_bytes.decode('utf-8')}\n--- {cfg_name} ---\n{norm_text}",
            )

        run_reports[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "stdout_sha256": out_sha,
            "checks": int(summary_kv["checks"]),
            "failures": int(summary_kv["failures"]),
            "leaks": int(summary_kv["leaks"]),
            "digest": summary_kv["digest"],
            "s1": parse_kv(lines[0]),
            "s2": parse_kv(lines[1]),
            "s3": parse_kv(lines[2]),
            "s4": parse_kv(lines[3]),
            "s5": parse_kv(lines[4]),
            "s6": parse_kv(lines[5]),
            "s7": parse_kv(lines[6]),
            "s8": parse_kv(lines[7]),
        }
        print(
            f"[RUN] {cfg_name}: PASS checks={summary_kv['checks']} leaks=0 "
            f"digest={summary_kv['digest']} stdout_sha256={out_sha[:16]}.. ({elapsed:.2f}s)",
            flush=True,
        )

    return {
        "parity_byte_identical": True,
        "parity_stdout_sha256": baseline_sha,
        "parity_digest": baseline_digest,
        "canonical_stdout": baseline_bytes.decode("utf-8") if baseline_bytes else "",
        "configs": run_reports,
    }


def run_repo_gates(out: Path, env: dict[str, str]) -> dict:
    log_dir = out / "logs" / "repo_gates"
    docs_res, _ = invoke(log_dir, "check_docs", sys.executable, "-B", "scripts/check_docs.py", cwd=ROOT, env=env)
    docs_line = docs_res.stdout.strip().splitlines()[-1] if docs_res.stdout.strip() else ""
    require(docs_line.startswith("OK "), f"check_docs unexpected output: {docs_res.stdout}")

    unit_res, _ = invoke(
        log_dir,
        "scripts_unittest",
        sys.executable,
        "-B",
        "-m",
        "unittest",
        "discover",
        "-s",
        "scripts",
        "-p",
        "test_*.py",
        cwd=ROOT,
        env=env,
    )
    unit_text = (unit_res.stdout + "\n" + unit_res.stderr).strip()
    m = re.search(r"Ran (\d+) tests?", unit_text)
    ran = int(m.group(1)) if m else 0
    last_line = unit_text.splitlines()[-1].strip() if unit_text.splitlines() else ""
    require(ran > 0 and last_line.startswith("OK"), f"scripts unittest failed:\n{unit_text}")
    print(f"[GATES] check_docs: {docs_line} | scripts unittest: {ran}/{ran} {last_line}", flush=True)
    return {"check_docs": docs_line, "scripts_unittest_ran": ran, "scripts_unittest_ok": True}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--skip-repo-checks", action="store_true")
    parser.add_argument("--require-live-sdk", action="store_true", help="Fail if live slangc/Vulkan SDK is missing")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "--output must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    versions = {}
    for tool in ("em++", "node", "python"):
        r, _ = invoke(out / "logs", f"ver_{tool.replace('+', 'p')}", tool, "--version", env=env)
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""
    for opt_tool in ("cmake", "ninja"):
        if which_tool(opt_tool, env):
            r, _ = invoke(out / "logs", f"ver_{opt_tool}", opt_tool, "--version", env=env)
            versions[opt_tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""
        else:
            versions[opt_tool] = "absent (direct-em++ fallback)"

    stl_checked = check_stl_purity()
    print(f"[STL] ADR-0012 static source scan clean: {len(stl_checked)} files", flush=True)

    g06_dir = export_g06_samples(out, env)
    offline = generate_offline_artifacts(out, g06_dir, require_live_sdk=args.require_live_sdk)
    san = run_sanitizer_selfcheck(out, env)

    builds = {
        "wasm": build_config(out, "wasm", sanitizer="", env=env),
    }
    for mode in ("address", "undefined"):
        if san["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = build_config(out, f"wasm_{mode}", sanitizer=mode, env=env)

    require(
        "wasm_address" in builds and "wasm_undefined" in builds and san["emscripten_wasm32"]["leak"]["status"] == "LIVE",
        "Emscripten ASan, UBSan, and LSan must all be LIVE",
    )

    suite_report = run_suite(out, builds, offline, env)
    gates_report = None if args.skip_repo_checks else run_repo_gates(out, env)

    summary = {
        "versions": versions,
        "toolchain_root": env.get("NOVA_TOOLCHAIN_ROOT", ""),
        "em_cache": env.get("EM_CACHE", ""),
        "stl_checked_sources": stl_checked,
        "offline_artifacts": offline,
        "sanitizer_selfcheck": san,
        "builds": {k: {"wasm": v["wasm"], "sanitizer": v["sanitizer"], "builder": v["builder"]} for k, v in builds.items()},
        "suite": suite_report,
        "repo_gates": gates_report,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(f"ALL PASS: summary written to {out / 'summary.json'}", flush=True)


if __name__ == "__main__":
    main()
