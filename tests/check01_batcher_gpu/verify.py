"""M5 CHECK-01 Formal Batcher2D::SubmitToDevice Hardware Readback Verification
(Chrome 158 WebGL2 with real WEBGL_lose_context; ADR-0021: Win32 Vulkan retired)."""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_check01_batcher_gpu"
SDK = Path(os.environ.get("VULKAN_SDK") or (BASE / "tools/vulkan-sdk-1.4.363.1"))
SLANG = Path(
    os.environ.get("NOVA_SLANGC")
    or os.environ.get("NOVA_SLANG")
    or shutil.which("slangc")
    or (BASE / "tools/slang-2026.24/bin/slangc.exe")
)
CROSS = Path(
    os.environ.get("NOVA_SPIRV_CROSS")
    or (str(SDK / "Bin/spirv-cross.exe") if (SDK / "Bin/spirv-cross.exe").is_file() else None)
    or shutil.which("spirv-cross")
    or (SDK / "Bin/spirv-cross.exe")
)
VAL = Path(
    os.environ.get("NOVA_SPIRV_VAL")
    or (str(SDK / "Bin/spirv-val.exe") if (SDK / "Bin/spirv-val.exe").is_file() else None)
    or shutil.which("spirv-val")
    or (SDK / "Bin/spirv-val.exe")
)
CHROME = Path(os.environ.get("NOVA_CHROME") or "C:/Program Files/Google/Chrome/Application/chrome.exe")

# Frozen before first capture: exact pixel parity across paths and device epochs.
MAX_CHANNEL = 0
MAX_PIXELS = 0
WIDTH = 256
HEIGHT = 256
NAMES = ("initial", "restored")

EXPECTED_BATCHES = 8
EXPECTED_INST_DRAWS = 2
EXPECTED_INDEXED_DRAWS = 6
EXPECTED_IDX16_DRAWS = 4
EXPECTED_IDX32_DRAWS = 2
EXPECTED_INDEXED_ELEMS = 42
EXPECTED_INST_ELEMS = 4
EXPECTED_VERTS = 28
EXPECTED_UPLOAD_BYTES = EXPECTED_INST_ELEMS * 48 + EXPECTED_VERTS * 20 + 30 * 2 + 12 * 4

EXPECTED_NEGATIVES = (
    "neg_empty_bindings",
    "neg_wrong_binding_count",
    "neg_missing_texture_slot",
    "neg_wrong_binding_type",
    "neg_swapped_texture_slots",
    "neg_wrong_sampler",
    "neg_old_epoch_color_target",
    "neg_old_epoch_bind_group",
    "neg_old_epoch_index_buffer",
    "neg_old_epoch_compiled_frame",
)

RHI = runpy.run_path(str(ROOT / "tests/rhi/verify.py"))

COMPILE_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
FORBIDDEN_TRACE = re.compile(
    r"[/\\](windows\.h|vulkan\w*\.h|gl\.h|glfw3?\.h|SDL\w*\.h|imgui\w*\.h|d3d\w+\.h|dxgi\.h|"
    r"scripting|editor|shells|third_party)[/\\\s]?",
    re.I,
)
STL_CONTAINER_SYMBOL_PATTERN = re.compile(
    r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<"
)

ALLOWED_INCLUDES = {
    "inttypes.h", "stdint.h", "stdio.h", "string.h",
    "batcher2d.hpp", "check01_scene.hpp", "commands/command_encoder.hpp",
    "device/device_base.hpp", "draw_types.hpp", "gpu_shaders.hpp",
    "graphics2d.hpp", "memory/allocator.hpp", "text/string_view.hpp",
    "webgl2_device.hpp",
}


def require(condition, message):
    if not condition:
        raise RuntimeError(str(message))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False), encoding="utf-8")


def scan_own_cpp(paths):
    for path in paths:
        text = path.read_text(encoding="utf-8")
        require(not re.search(r"\bstd\b|__gnu_cxx", text), f"STL namespace in {path}")
        for header in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)', text, re.M):
            require(header in ALLOWED_INCLUDES, f"unexpected include '{header}' in {path}")


def audit_no_manual_bypass(scene_text):
    require("batcher.SubmitToDevice(" in scene_text, "scene must submit via Batcher2D::SubmitToDevice")
    for forbidden in ("enc.Draw(", "enc.DrawIndexed(", "enc.BeginRenderPass(", "encoder.Draw(",
                      "encoder.DrawIndexed(", "encoder.BeginRenderPass("):
        require(forbidden not in scene_text, f"manual draw/pass encoding bypass detected: {forbidden}")


def parse_kv_lines(lines, prefix):
    records = []
    for line in lines:
        if not line.startswith(prefix + " "):
            continue
        item = {}
        for token in line.split()[1:]:
            if "=" not in token:
                continue
            k, v = token.split("=", 1)
            if re.fullmatch(r"-?\d+", v):
                item[k] = int(v)
            else:
                item[k] = v
        records.append(item)
    return records


def verify_capture_records(records, label):
    require(len(records) == 2, f"{label}: expected 2 capture records (initial+restored), got {len(records)}")
    by_phase = {r.get("phase"): r for r in records}
    require(set(by_phase.keys()) == {"initial", "restored"}, f"{label}: phases mismatch {set(by_phase.keys())}")
    for phase in ("initial", "restored"):
        r = by_phase[phase]
        require(r.get("submitCalls") == 1, f"{label} {phase}: expected SubmitToDevice submitCalls=1, got {r}")
        require(r.get("chunks") == 1 and r.get("batches") == EXPECTED_BATCHES
                and r.get("drawCalls") == EXPECTED_BATCHES, f"{label} {phase}: batch/draw count mismatch: {r}")
        require(r.get("instDraws") == EXPECTED_INST_DRAWS, f"{label} {phase}: instDraws mismatch: {r}")
        require(r.get("indexedDraws") == EXPECTED_INDEXED_DRAWS
                and r.get("proxyDrawIndexed") == EXPECTED_INDEXED_DRAWS
                and r.get("proxySetIdx") == EXPECTED_INDEXED_DRAWS,
                f"{label} {phase}: hardware DrawIndexed count mismatch (no CPU expansion allowed): {r}")
        require(r.get("idx16Draws") == EXPECTED_IDX16_DRAWS and r.get("idx32Draws") == EXPECTED_IDX32_DRAWS,
                f"{label} {phase}: index format breakdown mismatch: {r}")
        require(r.get("scissorSets", 0) >= 3, f"{label} {phase}: expected >= 3 SetScissor commands: {r}")
        require(r.get("indexedElems") == EXPECTED_INDEXED_ELEMS
                and r.get("instElems") == EXPECTED_INST_ELEMS
                and r.get("verts") == EXPECTED_VERTS
                and r.get("indices") == EXPECTED_INDEXED_ELEMS,
                f"{label} {phase}: geometry totals mismatch: {r}")
        require(r.get("uploadBytes") == EXPECTED_UPLOAD_BYTES, f"{label} {phase}: upload size mismatch: {r}")
    require(by_phase["initial"]["epoch"] != by_phase["restored"]["epoch"],
            f"{label}: expected distinct device epoch after rebuild")
    require(by_phase["initial"]["orderHash"] == by_phase["restored"]["orderHash"],
            f"{label}: orderHash changed across rebuild")
    return by_phase


def verify_graph_records(records, label):
    require([r.get("phase") for r in records] == list(NAMES), f"{label}: graph phases mismatch: {records}")
    for r in records:
        require(r.get("writes", 0) > 0 and r.get("submits") == 1 and r.get("waits") == 0
                and r.get("drawCalls") == EXPECTED_BATCHES and r.get("uploadBytes") == EXPECTED_UPLOAD_BYTES
                and r.get("pixelDiff") == 0, f"{label}: graph recording or readback mismatch: {r}")
    return {r["phase"]: r for r in records}


def verify_negative_records(records, label):
    by_name = {r.get("name"): r for r in records}
    require(set(by_name.keys()) == set(EXPECTED_NEGATIVES),
            f"{label}: missing negative checks: expected={set(EXPECTED_NEGATIVES)} got={set(by_name.keys())}")
    for name in EXPECTED_NEGATIVES:
        r = by_name[name]
        require(r.get("rejected") == 1 and r.get("submits") == 0 and r.get("ringUsed") == 0,
                f"{label}: negative case {name} not cleanly rejected: {r}")
    return by_name


def verify_webgl2_draws(draws, shaders):
    quad_expect = dict(
        # location 0: vec4(0x8B52), 1: vec2(0x8B50), 2: uvec4(0x8DC8), 3: uint(0x1405), 4: vec4(0x8B52)
        inputs=[[0, 0x8B52, 1], [1, 0x8B50, 1], [2, 0x8DC8, 1], [3, 0x1405, 1], [4, 0x8B52, 1]],
        units={u: [0x8B5E, unit] for u, unit in shaders["quad2d.frag"]["glUnits"].items()},
    )
    mesh_expect = dict(
        # location 0: vec2(0x8B50), 1: uvec4(0x8DC8), 2: vec2(0x8B50)
        inputs=[[0, 0x8B50, 1], [1, 0x8DC8, 1], [2, 0x8B50, 1]],
        units={u: [0x8B5E, unit] for u, unit in shaders["mesh2d.frag"]["glUnits"].items()},
    )

    # In each epoch the direct submission is followed by graph recording.
    restored_flags = (False, False, True, True)
    runs = len(restored_flags)
    require(len(draws) == EXPECTED_BATCHES * runs,
            f"expected {EXPECTED_BATCHES * runs} direct + graph WebGL2 draws, got {len(draws)}")
    for d in draws:
        require(d.get("kind") != "arrays", f"non-instanced/expanded drawArrays fallback forbidden: {d}")

    expected_phase = [
        # (kind, count, instances, indexType, indexOffset, scissorBox, isMesh)
        ("indexed", 12, 1, 0x1403, 0, [0, 0, 256, 256], True),
        ("indexed", 6, 1, 0x1403, 24, [0, 0, 256, 256], True),
        ("instanced", 6, 3, 0, 0, [0, 0, 256, 256], False),
        ("indexed", 6, 1, 0x1403, 36, [24, 36, 84, 72], True),
        ("indexed", 6, 1, 0x1403, 48, [24, 36, 84, 72], True),
        ("instanced", 6, 1, 0, 0, [24, 36, 84, 72], False),
        ("indexed", 6, 1, 0x1405, 0, [0, 0, 256, 256], True),
        ("indexed", 6, 1, 0x1405, 24, [0, 0, 256, 256], True),
    ]

    total_indexed = 0
    total_instanced = 0
    for phase_idx, restored in enumerate(restored_flags):
        phase_draws = draws[phase_idx * EXPECTED_BATCHES : (phase_idx + 1) * EXPECTED_BATCHES]
        for idx, (d, exp) in enumerate(zip(phase_draws, expected_phase)):
            kind, count, instances, idx_type, idx_off, scissor_box, is_mesh = exp
            require(d.get("restored") is restored, f"draw[{phase_idx}:{idx}] restored flag mismatch: {d}")
            require(d.get("kind") == kind and d.get("count") == count and d.get("instances") == instances,
                    f"draw[{phase_idx}:{idx}] kind/count/instances mismatch: expected={exp} got={d}")
            require(d.get("scissorEnabled") is True and d.get("scissorBox") == scissor_box,
                    f"draw[{phase_idx}:{idx}] hardware scissor mismatch: expected={scissor_box} got={d}")
            if is_mesh:
                require(d.get("indexBound") is True and d.get("indexType") == idx_type
                        and d.get("indexOffset") == idx_off,
                        f"draw[{phase_idx}:{idx}] hardware DrawIndexed binding mismatch: {d}")
                require(d.get("inputs") == mesh_expect["inputs"] and d.get("units") == mesh_expect["units"],
                        f"draw[{phase_idx}:{idx}] canonical Vertex2D GLSL reflection mismatch: {d}")
                total_indexed += 1
            else:
                require(d.get("inputs") == quad_expect["inputs"] and d.get("units") == quad_expect["units"],
                        f"draw[{phase_idx}:{idx}] canonical Instance2D GLSL reflection mismatch: {d}")
                total_instanced += 1

    require(total_indexed == EXPECTED_INDEXED_DRAWS * runs and total_instanced == EXPECTED_INST_DRAWS * runs,
            f"unexpected draw totals: indexed={total_indexed} instanced={total_instanced}")
    return dict(totalDraws=len(draws), indexedDraws=total_indexed, instancedDraws=total_instanced)


def difference(left, right):
    delta = ImageChops.difference(left, right)
    maximum = max(high for _, high in delta.getextrema())
    count = sum(any(pixel) for pixel in delta.getdata())
    return dict(maxChannel=maximum, pixels=count)


def verify_pixel_probes(img, label):
    bg = (20, 28, 41, 255)
    probes = {}
    def px(x, y):
        return img.getpixel((x, y))

    # Clear background
    probes["bg_4_4"] = list(px(4, 4))
    require(px(4, 4) == bg, f"{label} bg(4,4) mismatch: {px(4, 4)}")

    # Batch 0: Merged Uint16 IndexedMesh20B (Atlas A Tile 0 + Tile 1 with relocated indices)
    probes["mesh0a_crimson"] = list(px(20, 20))
    probes["mesh0a_gold"] = list(px(32, 20))
    probes["mesh0b_teal"] = list(px(20, 76))
    probes["mesh0b_lime"] = list(px(40, 96))
    require(px(20, 20) == (220, 48, 56, 255), f"{label} mesh0a crimson: {px(20, 20)}")
    require(px(32, 20) == (248, 200, 48, 255), f"{label} mesh0a gold: {px(32, 20)}")
    require(px(20, 76) == (24, 156, 168, 255), f"{label} mesh0b teal: {px(20, 76)}")
    require(px(40, 96) == (120, 248, 96, 255), f"{label} mesh0b lime: {px(40, 96)}")

    # Batch 1: Dual-texture IndexedMesh20B (Atlas B transparent emblem overlapping Batch 0)
    probes["mesh1_border_gold"] = list(px(42, 34))
    probes["mesh1_cutout_preserves_atlasA"] = list(px(52, 44))
    probes["mesh1_blend_cross_over_atlasA"] = list(px(62, 56))
    probes["mesh1_blend_violet_over_bg"] = list(px(74, 44))
    require(px(42, 34) == (255, 176, 32, 255), f"{label} mesh1 opaque border: {px(42, 34)}")
    # Cutout window in Atlas B at local (12, 12) -> screen (52, 44), underlying Atlas A Tile 0 (36, 28) is crimson (chk=(3+2)&1==1 -> gold!)
    # Wait: (52-16=36, 44-16=28) -> (36//12 + 28//12) = 3 + 2 = 5 (odd -> gold (248, 200, 48, 255))
    require(px(52, 44) == (248, 200, 48, 255), f"{label} mesh1 alpha=0 cutout failed: {px(52, 44)}")
    # Semi-transparent magenta cross (240, 64, 208, 160) blended over Atlas A gold/crimson
    blend_cross = px(62, 56)
    require(blend_cross != (240, 64, 208, 255) and blend_cross != bg and blend_cross[2] > 120,
            f"{label} mesh1 alpha blend over Atlas A failed: {blend_cross}")
    blend_bg = px(74, 44)
    require(blend_bg != bg and blend_bg != (96, 40, 160, 255) and blend_bg[2] > 80,
            f"{label} mesh1 alpha blend over bg failed: {blend_bg}")

    # Batch 2: K=2 multi-texture InstancedQuad48B (Atlas A slot 0 + Atlas B slot 1 in one draw)
    probes["inst_slot0_stripes"] = list(px(124, 20))
    probes["inst_slot1_glyph_M"] = list(px(150, 40))
    probes["inst_slot0_semi_alpha"] = list(px(196, 20))
    require(px(124, 20) == (48, 104, 240, 255), f"{label} inst slot 0 stripes: {px(124, 20)}")
    require(px(150, 40) == (255, 240, 96, 255), f"{label} inst slot 1 glyph M: {px(150, 40)}")
    semi = px(196, 20)
    require(semi != (220, 48, 56, 255) and semi != bg and 130 <= semi[0] <= 160,
            f"{label} inst semi-transparent alpha blend: {semi}")

    # Batch 3/4/5: Hardware Scissor [24..108, 148..220)
    probes["scissor_inside_atlasA"] = list(px(30, 206))
    probes["scissor_inside_blendB"] = list(px(50, 174))
    probes["scissor_inside_glyph_cyan"] = list(px(78, 196))
    probes["scissor_out_left"] = list(px(20, 180))
    probes["scissor_out_right"] = list(px(110, 180))
    probes["scissor_out_top"] = list(px(60, 144))
    probes["scissor_out_bottom"] = list(px(60, 224))
    require(px(30, 206) != bg, f"{label} scissor inside Atlas A missing: {px(30, 206)}")
    require(px(50, 174) != bg, f"{label} scissor inside Atlas B missing: {px(50, 174)}")
    require(px(78, 196) == (96, 248, 255, 255), f"{label} scissor inside cyan glyph missing: {px(78, 196)}")
    for edge_name, pt in (("left", (20, 180)), ("right", (110, 180)), ("top", (60, 144)), ("bottom", (60, 224))):
        require(px(*pt) == bg, f"{label} hardware scissor leak on {edge_name} edge {pt}: {px(*pt)}")

    # Batch 6/7: Unclipped Uint32 IndexedMesh20B after PopClipRect
    probes["uint32_atlasA"] = list(px(156, 160))
    probes["uint32_atlasB_glyph"] = list(px(174, 180))
    require(px(156, 160) == (48, 104, 240, 255), f"{label} Uint32 mesh Atlas A: {px(156, 160)}")
    require(px(174, 180) == (120, 248, 96, 255), f"{label} Uint32 mesh Atlas B glyph: {px(174, 180)}")
    return probes


class Runner:
    def __init__(self, out_dir):
        self.out = out_dir
        self.out.mkdir(parents=True, exist_ok=True)
        self.run = Path(tempfile.mkdtemp(prefix="run-", dir=out_dir))
        self.tc = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or BASE / "TASK-008-03/toolchain")
        self.em = self.tc / "emsdk/install/emscripten"
        if not self.em.is_dir():
            emxx_path = shutil.which("em++")
            if emxx_path:
                self.em = Path(emxx_path).resolve().parent
        require(self.em.is_dir(), f"Emscripten toolchain not found (checked NOVA_TOOLCHAIN_ROOT and PATH): {self.em}")
        env_em_cache = os.environ.get("EM_CACHE", "").strip()
        if env_em_cache:
            self.em_cache = Path(env_em_cache).resolve()
            require(not self.em_cache.is_relative_to(ROOT), "EM_CACHE must be outside repository")
        else:
            self.em_cache = self.out / "em_cache"
        seed_cache = self.em / "cache"
        # An explicit EM_CACHE may be shared by parallel verifiers. Only
        # emcc can safely initialize or lock that cache.
        if not env_em_cache and not (self.em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
            self.em_cache.mkdir(parents=True, exist_ok=True)
            shutil.copytree(
                seed_cache,
                self.em_cache,
                dirs_exist_ok=True,
                ignore=shutil.ignore_patterns("*.lock"),
            )
        self.em_cache.mkdir(parents=True, exist_ok=True)
        self.env = os.environ.copy()
        inherited = [p for p in self.env.get("PATH", "").split(os.pathsep) if p]
        path_prefix = [str(self.em)]
        if (self.tc / "emsdk/install/bin").is_dir():
            path_prefix.append(str(self.tc / "emsdk/install/bin"))
        if self.tc.is_dir():
            path_prefix.append(str(self.tc))
        self.env.update(
            PATH=os.pathsep.join([*path_prefix, *inherited]),
            EM_CACHE=str(self.em_cache),
            TEMP=str(self.run), TMP=str(self.run), TMPDIR=str(self.run), PYTHONDONTWRITEBYTECODE="1",
        )
        if not self.env.get("EM_CONFIG") and (self.tc / "emsdk/.emscripten").is_file():
            self.env["EM_CONFIG"] = str(self.tc / "emsdk/.emscripten")
        self.emcmake = self._resolve_tool([self.em / "emcmake.bat", self.em / "emcmake"], ["emcmake.bat", "emcmake"])
        self.emxx = self._resolve_tool([self.em / "em++.bat", self.em / "em++"], ["em++.bat", "em++"])
        self.ninja = self._resolve_tool([self.tc / "ninja.exe"], ["ninja", "ninja.exe"])
        self.llvm_nm = self._resolve_tool(
            [self.tc / "emsdk/install/bin/llvm-nm.exe", self.em.parent / "bin/llvm-nm.exe"],
            ["llvm-nm", "llvm-nm.exe", "emnm"],
        )
        self.commands = []
        print("Run:", self.run, flush=True)

    def _resolve_tool(self, candidates, which_names):
        for cand in candidates:
            p = Path(cand)
            if p.is_file():
                return p
        for name in which_names:
            found = shutil.which(name, path=self.env.get("PATH"))
            if found:
                return Path(found)
        raise RuntimeError(f"required tool not found: candidates={candidates} which={which_names}")

    def execute(self, label, *args, cwd=None):
        cmd = RHI["wrap_command"](args)
        self.commands.append(dict(name=label, command=cmd, cwd=str(cwd or self.run)))
        save(self.run / "commands.json", self.commands)
        proc = subprocess.run(cmd, cwd=cwd or self.run, env=self.env, capture_output=True,
                              encoding="utf-8", errors="replace", timeout=600)
        log = proc.stdout + proc.stderr
        (self.run / (label + ".log")).write_text(log, encoding="utf-8")
        require(proc.returncode == 0, label + "\n" + log[-3500:])
        return log.strip()

    def compile_shaders(self):
        specs = (
            ("quad2d", [(0, "vec4"), (1, "vec2"), (2, "uvec4"), (3, "uint"), (4, "vec4")], 2),
            ("mesh2d", [(0, "vec2"), (1, "uvec4"), (2, "vec2")], 1),
        )
        data = {}
        embedded = {"webgl2": []}
        for name, expected_inputs, tex_count in specs:
            source = HERE / "shaders" / f"{name}.slang"
            data[source.name] = digest(source)
            varyings = None
            for stage, short in (("vertex", "vert"), ("fragment", "frag")):
                key = f"{name}.{short}"
                spv = self.run / f"{key}.spv"
                glsl = self.run / f"{key}.glsl"
                self.execute(key, SLANG, source, "-entry", stage + "Main", "-stage", stage,
                             "-target", "spirv", "-profile", "spirv_1_3", "-O1", "-o", spv)
                require(spv.read_bytes()[4:8] == b"\x00\x03\x01\x00", f"{key}: SPIR-V 1.3 required")
                self.execute(key + ".val", VAL, "--target-env", "vulkan1.3", spv)
                reflection = json.loads(self.execute(key + ".reflect", CROSS, spv, "--reflect"))
                require(reflection["entryPoints"] == [{"name": "main", "mode": short}], key)
                inputs, outputs = [sorted((v["location"], v["type"]) for v in reflection.get(side, []))
                                   for side in ("inputs", "outputs")]
                if short == "vert":
                    require(inputs == expected_inputs,
                            f"{key} vertex input mismatch: got={inputs} expected={expected_inputs}")
                    varyings = outputs
                else:
                    require(inputs == varyings and outputs == [(0, "vec4")],
                            f"{key} fragment interface mismatch: in={inputs} out={outputs}")
                bindings = [(kind, x["set"], x["binding"]) for kind in ("separate_images", "separate_samplers")
                            for x in reflection.get(kind, [])]
                if short == "frag":
                    expected_b = ([("separate_images", 0, i) for i in range(tex_count)] +
                                  [("separate_samplers", 0, tex_count + i) for i in range(tex_count)])
                else:
                    expected_b = []
                require(bindings == expected_b and not any(reflection.get(k) for k in
                        ("ubos", "ssbos", "textures", "push_constants", "images")),
                        f"{key} binding mismatch: got={bindings} expected={expected_b}")

                flags = ["--fixup-clipspace"] if short == "vert" else []
                for loc, _ in varyings:
                    flags.extend(["--rename-interface-variable", "out" if short == "vert" else "in",
                                  str(loc), "varying" + str(loc)])
                self.execute(key + ".cross", CROSS, spv, "--es", "--version", "300", *flags, "--output", glsl)
                text = glsl.read_text(encoding="utf-8")
                uniforms = sorted(re.findall(r"uniform\s+(?:highp\s+)?sampler2D\s+(\w+);", text))
                expected_u = tex_count if short == "frag" else 0
                require(text.startswith("#version 300 es") and len(uniforms) == expected_u,
                        f"{key} GLSL ES 300 remap mismatch: {uniforms}")
                data[key] = dict(spv=digest(spv), glsl=digest(glsl), bindings=bindings, varyings=varyings,
                                 glUnits={u: idx for idx, u in enumerate(uniforms)})
                embedded["webgl2"].append(glsl.read_bytes())

        save(self.run / "shaders.json", data)
        for backend, modules in embedded.items():
            target = self.out / "shaders" / backend / "gpu_shaders.hpp"
            target.parent.mkdir(parents=True, exist_ok=True)
            lines = [
                "#pragma once",
                '#include "text/string_view.hpp"',
                "namespace nova::check01_batcher_gpu {",
                "struct OfflineShaderSet { StringView quad[2]; StringView mesh[2]; };",
                "inline OfflineShaderSet OfflineShaders() noexcept {",
            ]
            for i, blob in enumerate(modules):
                lines.append(f"    alignas(4) static const unsigned char s{i}[] = {{" +
                             ",".join(map(str, blob)) + ",0};")
            views = [f"StringView(reinterpret_cast<const char*>(s{i}), sizeof(s{i}) - 1u)" for i in range(4)]
            lines.append(f"    return {{{{{views[0]}, {views[1]}}}, {{{views[2]}, {views[3]}}}}};")
            lines.extend(["}", "}", ""])
            body = "\n".join(lines)
            if not target.exists() or target.read_text(encoding="utf-8") != body:
                target.write_text(body, encoding="utf-8")
            scan_own_cpp([target])
        return data

    def build(self):
        label = "web"
        build_dir = self.out / "build" / label
        cmake = [
            self.emcmake,
            "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir, "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DSHADER_DIR={(self.out / 'shaders').as_posix()}",
            f"-DCMAKE_MAKE_PROGRAM={self.ninja.as_posix()}",
        ]
        print("Building", label, flush=True)
        self.execute(label + "_configure", *cmake)
        self.execute(label + "_build", "cmake", "--build", build_dir, "--target", "check01_batcher_gpu", "-j", "6")
        return build_dir / "bin"

    def audit(self):
        label = "web"
        build_dir = self.out / "build" / label
        commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
        main_cmd = next(x["command"] for x in commands if Path(x["file"]).name.startswith("check01_"))
        includes = [inc for inc in re.findall(r"-I\S+", main_cmd) if "backends/" not in inc]
        includes.append(f"-I{HERE.as_posix()}")
        compiler = self.emxx
        probe = self.run / f"{label}_check01_scene.cpp"
        probe.write_text('#include "check01_scene.hpp"\n', encoding="utf-8")
        trace = self.execute(f"{label}_hdr_check01_scene", compiler, *includes,
                             *COMPILE_FLAGS, "-ffp-contract=off", "-H", "-fsyntax-only", probe)
        require(not FORBIDDEN_TRACE.search(trace), f"backend SDK leaked in check01_scene.hpp ({label})")

        obj = next((build_dir / "CMakeFiles/check01_batcher_gpu.dir").glob("check01_*.cpp.o*"))
        nm = self.llvm_nm
        symbols = self.execute(label + "_symbols", nm, "-C", obj)
        require(not STL_CONTAINER_SYMBOL_PATTERN.search(symbols), f"STL symbol leaked in {label}")

        link_map = (build_dir / "gpu.map").read_text(errors="replace")
        for req_lib in ("libnova_renderer_2d.a", "libnova_rhi_webgl2.a"):
            require(req_lib in link_map, f"missing {req_lib} in {label} link map")

        binary = build_dir / "bin" / "check01_batcher_gpu.wasm"
        return dict(bytes=binary.stat().st_size, sha256=digest(binary), linkMap=digest(build_dir / "gpu.map"))

    def run_browser(self, binary_dir, shaders):
        (binary_dir / "harness.html").write_bytes((HERE / "harness.html").read_bytes())
        server = RHI["ResultServer"](binary_dir)
        server.start()
        cmd = [
            str(CHROME), "--headless=new", "--enable-webgl", "--ignore-gpu-blocklist",
            "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
            f"--user-data-dir={self.run / 'profile'}", f"http://127.0.0.1:{server.port}/",
        ]
        save(self.run / "chrome-command.json", cmd)
        try:
            with (self.run / "chrome.log").open("wb") as log_file:
                proc = subprocess.Popen(cmd, cwd=self.run, env=self.env, stdout=log_file, stderr=log_file)
                try:
                    require(server.event.wait(90), f"Chrome timeout: {server.requests}")
                finally:
                    if proc.poll() is None:
                        subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"],
                                       capture_output=True, timeout=20, env=self.env)
                    try:
                        proc.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        # Only the browser launched with this run's private profile.
                        proc.kill()
                        proc.wait(timeout=30)
        finally:
            server.stop()

        result = server.result
        save(self.run / "browser.json", result)
        artifacts = result.pop("artifacts", [])
        draws = result.pop("draws", [])
        print("Browser summary:", {k: v for k, v in result.items() if k != "logs"}, flush=True)
        require(not result.get("error") and result["start"] == 0 and result["restore"] == 0
                and result["glError"] == 0 and not result["lost"]
                and result["events"] == ["webglcontextlost", "webglcontextrestored"]
                and len(artifacts) == 2 and "Chrome/" in result["agent"]
                and "WebGL 2.0" in result["version"] and bool(result.get("renderer"))
                and sum(s.startswith("glErrors=0 ") for s in result["logs"]) == 2
                and "leaks=0 bytes=0 invalid=0" in result["logs"]
                and result["logs"].count("live=0 pending=0") == 2,
                f"Chrome hardware/restore gate failed: {result}")

        draw_summary = verify_webgl2_draws(draws, shaders)
        result["drawSummary"] = draw_summary
        for i, blob in enumerate(artifacts):
            (self.run / f"gl{i}.rgba").write_bytes(base64.b64decode(blob, validate=True))
        return result

    def versions(self):
        commands = {
            "slang": (SLANG, "-version"), "cross": (CROSS, "--revision"), "val": (VAL, "--version"),
            "em++": (self.emxx, "--version"),
            "cmake": ("cmake", "--version"), "ninja": (self.ninja, "--version"),
            "gpu": ("C:/Windows/System32/nvidia-smi.exe", "--query-gpu=name,driver_version", "--format=csv,noheader"),
        }
        ver = {name: self.execute(name + "_version", *args).splitlines()[0] for name, args in commands.items()}
        ver.update(chrome=RHI["file_version"](CHROME), python=sys.version.split()[0], pillow=Image.__version__)
        chrome_major = int(ver["chrome"].split(".", 1)[0]) if ver["chrome"].split(".", 1)[0].isdigit() else 0
        require(chrome_major >= 120, f"Chrome >= 120 required, got {ver['chrome']}")
        return ver


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    own_sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    scan_own_cpp(own_sources)
    audit_no_manual_bypass((HERE / "check01_scene.hpp").read_text(encoding="utf-8"))

    runner = Runner(out_dir)
    versions = runner.versions()
    shaders = runner.compile_shaders()
    web_bin = runner.build()
    binaries = dict(web=runner.audit())

    print("Running Headless Chrome 158 WebGL2 ...", flush=True)
    gl_result = runner.run_browser(web_bin, shaders)
    gl_captures = verify_capture_records(parse_kv_lines(gl_result["logs"], "check01_capture"), "webgl2")
    gl_graph = verify_graph_records(parse_kv_lines(gl_result["logs"], "check01_graph"), "webgl2")
    gl_negatives = verify_negative_records(parse_kv_lines(gl_result["logs"], "neg_check"), "webgl2")

    gl_imgs = {}
    for i, name in enumerate(NAMES):
        gl_imgs[name] = Image.frombytes("RGBA", (WIDTH, HEIGHT), (runner.run / f"gl{i}.rgba").read_bytes())
        gl_imgs[name].save(runner.run / f"gl-{name}.png")

    comparisons = {
        "gl_initial_vs_restored": difference(gl_imgs["initial"], gl_imgs["restored"]),
    }
    for comp_name, metric in comparisons.items():
        require(metric["maxChannel"] <= MAX_CHANNEL and metric["pixels"] <= MAX_PIXELS,
                f"pixel diff exceeded threshold for {comp_name}: {metric}")

    probes = {
        "webgl2_initial": verify_pixel_probes(gl_imgs["initial"], "gl-initial"),
        "webgl2_restored": verify_pixel_probes(gl_imgs["restored"], "gl-restored"),
    }
    require(probes["webgl2_initial"] == probes["webgl2_restored"],
            "pixel probe parity mismatch across WebGL2 context recovery")

    report = dict(
        run=str(runner.run),
        versions=versions,
        binaries=binaries,
        shaders=shaders,
        webgl2=dict(captures=gl_captures, graph=gl_graph, negatives=gl_negatives,
                    renderer=gl_result["renderer"], version=gl_result["version"],
                    events=gl_result["events"], drawSummary=gl_result["drawSummary"]),
        comparisons=comparisons,
        probes=probes["webgl2_initial"],
        result="PASS",
    )
    save(runner.run / "report.json", report)
    print("CHECK-01 PASS:", json.dumps(comparisons), flush=True)


if __name__ == "__main__":
    main()
