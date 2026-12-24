"""High-intensity P0-4 shader compiler boundary, reflection parity, and determinism stress suite.

Runs end-to-end against the real installed Slang + Vulkan SDK (spirv-val, spirv-cross,
glslangValidator) without mocks and without modifying tools/shader_compiler/.
"""
import sys

sys.dont_write_bytecode = True

import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
import json
import math
import os
from pathlib import Path
import random
import re
import shutil
import stat
from tempfile import TemporaryDirectory, mkdtemp
import time

ROOT = Path(__file__).resolve().parents[2]
COMPILER_DIR = ROOT / "tools/shader_compiler"
if str(COMPILER_DIR) not in sys.path:
    sys.path.insert(0, str(COMPILER_DIR))

from nova_shader.compiler import (  # noqa: E402
    Compiler,
    INDEX,
    bind_variant,
    load_variant,
    pipeline_layout,
    pipeline_remap,
)
from nova_shader.reflection import TYPES as REFLECT_TYPES, VISIBILITY, validate_stage_varying_interface  # noqa: E402
from nova_shader.request import Request, ShaderError, STAGES, canonical, digest, normalize  # noqa: E402
from nova_shader.toolchain import Toolchain  # noqa: E402

DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/shader_stress")
SHADERS_REL = "tests/shader_stress/shaders/"
SHUFFLE_SEED = 20261215


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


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
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _is_root_path(path: Path) -> bool:
    return path == path.parent or (bool(path.anchor) and path == Path(path.anchor)) or len(path.parts) <= 1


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


def validate_output_dir(raw_output, repo_root: Path = ROOT) -> Path:
    if not isinstance(raw_output, (str, Path)):
        raise ValueError("--output must be a path string or Path")
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    if text.startswith(("\\\\?\\", "\\\\.\\", "//?/", "//./")):
        raise ValueError(f"--output must not use device path prefix: {raw_output}")
    raw_path = Path(text)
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
        else:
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

    resolved = normalized.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    roots = [repo_root.resolve()]
    if repo_root.parent != repo_root and (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be outside the repository ({root}): {candidate}")
    return resolved


def _reject_duplicate_json_keys(pairs):
    result = {}
    for key, value in pairs:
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


def strict_json_dumps(obj, *, indent=2) -> str:
    return json.dumps(obj, indent=indent, allow_nan=False)


def tree(folder):
    root = Path(folder)
    entries = {}
    for path in sorted(root.rglob("*"), key=lambda p: p.relative_to(root).as_posix()):
        check(not _is_reparse_point(path), f"symlink or junction not allowed in tree: {path}")
        if path.is_file():
            entries[path.relative_to(root).as_posix()] = digest(path.read_bytes())
    return entries


def expect_failure(errors, name, invoke, *, code=None, allowed_codes=None, position=None, contains=()):
    try:
        invoke()
    except ShaderError as exc:
        if code is not None:
            check(exc.code == code, f"{name}: expected code={code!r}, got {exc}")
        if allowed_codes is not None:
            check(exc.code in allowed_codes, f"{name}: expected code in {allowed_codes!r}, got {exc}")
        check(exc.line > 0 and exc.column > 0, f"{name}: invalid source coordinates in {exc}")
        if position is not None:
            check((exc.source, exc.line, exc.column) == position, f"{name}: expected pos {position}, got {exc}")
        text = str(exc)
        for needle in (contains if isinstance(contains, (list, tuple)) else (contains,)):
            if needle:
                check(needle in text, f"{name}: expected {needle!r} in {text}")
        errors[name] = {
            "code": exc.code,
            "source": exc.source,
            "line": exc.line,
            "column": exc.column,
            "message": text[:400],
        }
        return exc
    raise RuntimeError(f"{name}: unexpectedly accepted")


def build_stress_requests():
    """Construct the 36-module multi-domain permutation matrix + deep include + parity catalog."""
    requests = []

    # 1. 2D Canvas matrix: 5 linked V+F pairs (10 modules) covering all flags
    #    (USE_ALPHA_CLIP, USE_PALETTE_TINT, USE_SECOND_SAMPLER, BLEND_MODE in {0,1,2}) + FBO surface.
    src_2d = SHADERS_REL + "matrix/canvas2d.slang"
    combos_2d = [
        (0, 0, 0, 0, "direct"),
        (1, 0, 1, 1, "direct"),
        (0, 1, 0, 2, "direct"),
        (1, 1, 1, 0, "direct"),
        (1, 1, 1, 1, "fbo"),
    ]
    for clip, pal, smp2, blend, surface in combos_2d:
        defs = (
            f"USE_ALPHA_CLIP={clip}",
            f"USE_PALETTE_TINT={pal}",
            f"USE_SECOND_SAMPLER={smp2}",
            f"BLEND_MODE={blend}",
        )
        requests.append(Request("stress_2d", src_2d, "vertexMain", "vertex", defs, surface=surface))
        requests.append(Request("stress_2d", src_2d, "fragmentMain", "fragment", defs, surface=surface))

    # 2. UI Panel matrix: 4 linked V+F pairs (8 modules) covering
    #    USE_ROUNDED_CORNERS, USE_NINE_SLICE, USE_CLIP_MASK, PREMULTIPLIED_ALPHA.
    src_ui = SHADERS_REL + "matrix/ui_panel.slang"
    ui_combos = [
        (0, 0, 0, 0),
        (1, 0, 0, 1),
        (0, 1, 1, 0),
        (1, 1, 1, 1),
    ]
    for rounded, nine_slice, clip_mask, premul in ui_combos:
        defs = (
            f"USE_ROUNDED_CORNERS={rounded}",
            f"USE_NINE_SLICE={nine_slice}",
            f"USE_CLIP_MASK={clip_mask}",
            f"PREMULTIPLIED_ALPHA={premul}",
        )
        requests.append(Request("stress_ui", src_ui, "vertexMain", "vertex", defs))
        requests.append(Request("stress_ui", src_ui, "fragmentMain", "fragment", defs))

    # 3. SDF Glyph matrix: full 2x2 (SDF_OUTLINE x SDF_SHADOW) with SDF_MULTICHANNEL toggle -> 4 V+F pairs (8 modules).
    src_sdf = SHADERS_REL + "matrix/sdf_glyph.slang"
    for outline in (0, 1):
        for shadow in (0, 1):
            msdf = (outline + shadow) % 2
            defs = (
                f"SDF_OUTLINE={outline}",
                f"SDF_SHADOW={shadow}",
                f"SDF_MULTICHANNEL={msdf}",
            )
            requests.append(Request("stress_sdf", src_sdf, "vertexMain", "vertex", defs))
            requests.append(Request("stress_sdf", src_sdf, "fragmentMain", "fragment", defs))

    # 4. Compute Particle matrix: 4 SPIR-V 1.3 compute variants covering WG_X={8,16,64} & storage buffers.
    src_comp = SHADERS_REL + "matrix/particle_sim.slang"
    comp_combos = [
        (8, 0, 0, 0),
        (8, 1, 1, 1),
        (16, 1, 0, 1),
        (64, 0, 1, 1),
    ]
    for wgx, grav, turb, ro in comp_combos:
        defs = (
            f"WG_X={wgx}",
            f"USE_GRAVITY={grav}",
            f"USE_TURBULENCE={turb}",
            f"USE_READONLY_PARAMS={ro}",
        )
        requests.append(
            Request("stress_compute", src_comp, "computeMain", "compute", defs, profiles=("spirv13",))
        )

    # 5. Deep transitive include chain (depth 10 + diamond DAG + comment decoys) -> 1 V+F pair (2 modules).
    src_deep = SHADERS_REL + "deep/entry.slang"
    requests.append(Request("stress_deep", src_deep, "vertexMain", "vertex"))
    requests.append(Request("stress_deep", src_deep, "fragmentMain", "fragment"))

    # 6. Cross-frontend parity: Slang vs GLSL 450 using all 4 BindGroups (0..3) and 1-tex-2-sampler -> 4 modules.
    requests.append(Request("parity_slang", SHADERS_REL + "parity/multi_group.slang", "vertexMain", "vertex"))
    requests.append(Request("parity_slang", SHADERS_REL + "parity/multi_group.slang", "fragmentMain", "fragment"))
    requests.append(Request("parity_glsl", SHADERS_REL + "parity/multi_group.vert", "main", "vertex"))
    requests.append(Request("parity_glsl", SHADERS_REL + "parity/multi_group.frag", "main", "fragment"))

    return requests


def check_stage_interface(refl, raw):
    """Check published locations against SPIR-V, independently of the ES linker."""
    label = f"{refl['request']['shaderId']} {refl['stage']}"
    interface = refl.get("stageInterface")
    check(isinstance(interface, dict), f"{label}: missing stageInterface")
    for direction in ("inputs", "outputs"):
        slots = {}
        for item in raw.get(direction, []):
            if "location" not in item:
                continue  # Built-ins have no user location.
            location = item["location"]
            check(location not in slots, f"{label}: duplicate SPIR-V {direction} location={location}")
            slots[location] = item["type"]
        expected = [{"location": loc, "type": slots[loc]} for loc in sorted(slots)]
        actual = interface.get(direction)
        check(
            canonical(actual) == canonical(expected),
            f"{label}: stageInterface.{direction} differs from SPIR-V: {actual} != {expected}",
        )


def verify_cross_target_reflection(tools, products, scratch_dir):
    """Independently cross-check Slang/GLSL -> SPIR-V -> Nova reflection -> GLSL ES 300 & linker."""
    pairs = {}
    for product in products:
        refl = product.reflection
        req = refl["request"]
        if refl["stage"] != "compute":
            pair_key = canonical([req["shaderId"], req["frontend"], req["defines"], req["profiles"], req["surface"]])
            pairs.setdefault(pair_key, {})[refl["stage"]] = product

    def check_module(args):
        i, product = args
        refl = product.reflection
        req = refl["request"]
        stage = refl["stage"]
        expected_vis = VISIBILITY[stage]

        # 1. Verify SPIR-V 1.3 binary header + independent spirv-val + independent spirv-cross --reflect.
        check(product.spirv[:8] == bytes.fromhex("0302230700030100"), f"{req['shaderId']}: bad SPIR-V 1.3 header")
        mod_dir = scratch_dir / f"mod_{i}"
        mod_dir.mkdir(parents=True, exist_ok=True)
        (mod_dir / "module.spv").write_bytes(product.spirv)
        tools.run("spirv-val", ["--target-env", "vulkan1.1", "module.spv"], mod_dir, req["source"])
        raw = strict_json_loads(tools.run("spirv-cross", ["module.spv", "--reflect"], mod_dir, req["source"]))

        entries = [(ep["name"], ep["mode"]) for ep in raw["entryPoints"]]
        check(entries == [(req["entry"], STAGES[stage])], f"{req['shaderId']}: entry/stage mismatch {entries}")
        if stage == "compute":
            check(
                refl["workgroupSize"] == raw["entryPoints"][0].get("workgroup_size"),
                f"{req['shaderId']}: compute workgroupSize mismatch",
            )
        else:
            check_stage_interface(refl, raw)

        raw_slots = {}
        for category, nova_type in REFLECT_TYPES.items():
            for item in raw.get(category, []):
                slot = (item["set"], item["binding"])
                descriptor = "ReadOnlyStorageBuffer" if category == "ssbos" and item.get("readonly") else nova_type
                count = item.get("array", [1])[0]
                raw_slots[slot] = {
                    "type": descriptor,
                    "blockSize": item.get("block_size"),
                    "count": count,
                    "visibility": expected_vis,
                }

        refl_slots = {}
        check(len(refl["groups"]) == 4, f"{req['shaderId']}: expected 4 BindGroups")
        for g_idx, group in enumerate(refl["groups"]):
            check(group["group"] == g_idx, f"{req['shaderId']}: group index drift")
            prev_binding = -1
            for flat_idx, entry in enumerate(group["entries"]):
                check(entry["binding"] > prev_binding, f"{req['shaderId']}: bindings not sorted")
                prev_binding = entry["binding"]
                check(entry["flattenedSlot"] == flat_idx, f"{req['shaderId']}: flattenedSlot mismatch")
                check(entry["visibility"] == expected_vis, f"{req['shaderId']}: visibility mismatch")
                slot = (g_idx, entry["binding"])
                refl_slots[slot] = {
                    "type": entry["type"],
                    "blockSize": entry.get("blockSize"),
                    "count": entry["count"],
                    "visibility": entry["visibility"],
                }
        check(refl_slots == raw_slots, f"{req['shaderId']}: SPIR-V vs Nova reflection mismatch:\n{refl_slots}\n!=\n{raw_slots}")

        expected_layout_sha = digest(canonical([refl["groups"], refl["vertexLayout"], refl["pushConstants"]]))
        check(refl["layoutSha256"] == expected_layout_sha, f"{req['shaderId']}: layoutSha256 mismatch")
        check(product.record["layoutSha256"] == expected_layout_sha, f"{req['shaderId']}: record layoutSha256 mismatch")
        check(
            product.record["reflectionSha256"] == digest(canonical(refl)),
            f"{req['shaderId']}: record reflectionSha256 mismatch",
        )

        # 2. Verify GLSL ES 300 output & remap consistency against SPIR-V reflection.
        es_count = 0
        if product.es is not None:
            es_text = product.es.decode("utf-8")
            check(
                es_text.startswith("#version 300 es\nprecision highp float;\nprecision highp int;\n"),
                f"{req['shaderId']}: invalid ES 300 header",
            )
            check(not re.search(r"\blayout\s*\([^)]*\bbinding\s*=", es_text), f"{req['shaderId']}: forbidden binding=")
            check(not re.search(r"^#extension ", es_text, re.M), f"{req['shaderId']}: forbidden #extension")
            remap = refl["backendBindingRemap"]
            if stage == "vertex":
                check(remap["fixupClipspace"] is True, f"{req['shaderId']}: fixupClipspace false")
                check(
                    es_text.count("gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;") == 1,
                    f"{req['shaderId']}: depth fixup count != 1",
                )
                expect_flip = req["surface"] == "fbo"
                check(remap["flipVertY"] == expect_flip, f"{req['shaderId']}: flipVertY mismatch")
                check(
                    es_text.count("gl_Position.y = -gl_Position.y;") == int(expect_flip),
                    f"{req['shaderId']}: Y flip count mismatch",
                )
            else:
                check(remap["fixupClipspace"] is False and remap["flipVertY"] is False, "non-vertex remap flags set")

            covered = set()
            for u_idx, ub in enumerate(remap["uniformBlocks"]):
                slot = (ub["group"], ub["binding"])
                check(ub["uniformBlock"] == u_idx, f"{req['shaderId']}: non-sequential uniformBlock")
                check(ub["block"] == f"NovaBlock_{slot[0]}_{slot[1]}", f"{req['shaderId']}: bad UBO name")
                check(refl_slots[slot]["type"] == "UniformBuffer", f"{req['shaderId']}: non-UBO in uniformBlocks")
                check(re.search(rf"\buniform\s+{ub['block']}\s*\{{", es_text), f"{req['shaderId']}: missing UBO in ES")
                covered.add(slot)
            for t_idx, cs in enumerate(remap["combinedSamplers"]):
                img = tuple(cs["image"])
                smp = tuple(cs["sampler"])
                check(cs["textureUnit"] == t_idx, f"{req['shaderId']}: non-sequential textureUnit")
                check(
                    cs["uniform"] == f"novaTex_{img[0]}_{img[1]}_{smp[0]}_{smp[1]}",
                    f"{req['shaderId']}: bad combined sampler name",
                )
                check(refl_slots[img]["type"] == "SampledTexture", f"{req['shaderId']}: bad image slot")
                check(refl_slots[smp]["type"] == "Sampler", f"{req['shaderId']}: bad sampler slot")
                check(
                    re.search(rf"\buniform\s+(?:\w+\s+)?[iu]?sampler\w*\s+{cs['uniform']};", es_text),
                    f"{req['shaderId']}: missing combined sampler in ES",
                )
                covered.add(img)
                covered.add(smp)
            check(covered == set(refl_slots), f"{req['shaderId']}: remap does not cover all descriptors")
            check(len(remap["combinedSamplers"]) <= 16, f"{req['shaderId']}: >16 texture units")
            es_count = 1
        return es_count

    def check_pair(args):
        p_idx, stages = args
        vert = stages.get("vertex")
        frag = stages.get("fragment")
        check(vert is not None and frag is not None, "unpaired vertex/fragment in stress catalog")
        validate_stage_varying_interface(vert.reflection, frag.reflection)
        merged_layout = pipeline_layout(vert, frag)
        merged_remap = pipeline_remap(vert, frag)

        link_dir = scratch_dir / f"link_{p_idx}"
        link_dir.mkdir(parents=True, exist_ok=True)
        (link_dir / "prog.vert").write_bytes(vert.es)
        (link_dir / "prog.frag").write_bytes(frag.es)
        active = tools.run(
            "glslangValidator", ["-l", "-q", "prog.vert", "prog.frag"], link_dir, frag.reflection["request"]["source"]
        )

        es_block_sizes = {}
        for m in re.finditer(r"^(NovaBlock_\d+_\d+):.*\bsize\s+(\d+),", active, re.M):
            es_block_sizes[m.group(1)] = int(m.group(2))
        es_samplers = set(re.findall(r"^(novaTex_\d+_\d+_\d+_\d+):", active, re.M))

        layout_sizes = {(item["group"], item["binding"]): item.get("blockSize") for item in merged_layout}
        expected_blocks = {
            item["block"]: layout_sizes[(item["group"], item["binding"])] for item in merged_remap["uniformBlocks"]
        }
        expected_samplers = {item["uniform"] for item in merged_remap["combinedSamplers"]}

        check(
            es_block_sizes == expected_blocks,
            f"ES 300 linked UBO sizes differ from SPIR-V reflection: {es_block_sizes} != {expected_blocks}",
        )
        check(
            es_samplers == expected_samplers,
            f"ES 300 linked samplers differ from SPIR-V reflection: {es_samplers} != {expected_samplers}",
        )
        v_has_00 = any(e["binding"] == 0 for e in vert.reflection["groups"][0]["entries"])
        f_has_00 = any(e["binding"] == 0 for e in frag.reflection["groups"][0]["entries"])
        if v_has_00 and f_has_00:
            g0 = next(x for x in merged_layout if (x["group"], x["binding"]) == (0, 0))
            check(g0["visibility"] == 3, f"expected shared FrameUBO visibility=3, got {g0['visibility']}")
        return 1

    with ThreadPoolExecutor(max_workers=4) as pool:
        es_flags = list(pool.map(check_module, enumerate(products)))
        link_flags = list(pool.map(check_pair, enumerate(pairs.values())))

    return {"modules": len(products), "esModules": sum(es_flags), "linkedPairs": sum(link_flags)}


def strip_row_major_and_names(groups):
    """Canonical structural projection for comparing Slang vs GLSL 450 reflection parity."""
    out = []
    for g in groups:
        entries = []
        for e in g["entries"]:
            item = {
                "binding": e["binding"],
                "type": e["type"],
                "count": e["count"],
                "visibility": e["visibility"],
                "flattenedSlot": e["flattenedSlot"],
            }
            if "blockSize" in e:
                item["blockSize"] = e["blockSize"]
                item["members"] = [
                    {
                        "name": m["name"],
                        "type": m.get("elementType", m["type"]),
                        "offset": m["offset"],
                        "size": m["size"],
                        "array": m["array"],
                        "arrayStride": m["arrayStride"],
                        "matrixStride": m["matrixStride"],
                    }
                    for m in e["members"]
                ]
            else:
                item["resourceType"] = e["resourceType"]
            entries.append(item)
        out.append({"group": g["group"], "entries": entries})
    return out


def verify_domain_semantics_and_parity(products):
    """Verify domain-specific macro effects, compute workgroups, and Slang vs GLSL 450 parity."""
    by_id = {}
    for p in products:
        by_id.setdefault(p.record["shaderId"], []).append(p)

    # 2D assertions: palette adds group 1 UBO (48B), second sampler adds 2 combined samplers, FBO flips Y.
    p2d_frags = [p for p in by_id["stress_2d"] if p.reflection["stage"] == "fragment"]
    p2d_verts = [p for p in by_id["stress_2d"] if p.reflection["stage"] == "vertex"]
    check(len({p.record["spirvSha256"] for p in p2d_frags}) == 5, "2D macro matrix did not produce 5 distinct SPIR-V")
    check(len({p.record["glslEs300Sha256"] for p in p2d_verts}) == 2, "2D vertex direct vs fbo ES did not differ")
    for p in p2d_frags:
        defs = p.reflection["request"]["defines"]
        g1 = p.reflection["groups"][1]["entries"]
        if defs["USE_PALETTE_TINT"] == "1":
            check(len(g1) == 1 and g1[0]["blockSize"] == 48 and g1[0]["type"] == "UniformBuffer", "2D palette UBO")
        else:
            check(len(g1) == 0, "2D palette UBO leaked when disabled")
        samplers = p.reflection["backendBindingRemap"]["combinedSamplers"]
        if defs["USE_SECOND_SAMPLER"] == "1":
            check(
                [(s["image"], s["sampler"], s["textureUnit"]) for s in samplers]
                == [([2, 0], [2, 1], 0), ([2, 0], [2, 2], 1)],
                "2D 1-image-2-sampler remap mismatch",
            )
        else:
            check(len(samplers) == 1, "2D single sampler expected")

    # UI assertions: clip mask toggles 2nd combined sampler, all 4 variants distinct.
    pui_frags = [p for p in by_id["stress_ui"] if p.reflection["stage"] == "fragment"]
    check(len({p.record["spirvSha256"] for p in pui_frags}) == 4, "UI fragment matrix should have 4 distinct SPIR-V")
    for p in pui_frags:
        defs = p.reflection["request"]["defines"]
        samplers = p.reflection["backendBindingRemap"]["combinedSamplers"]
        check(len(samplers) == (2 if defs["USE_CLIP_MASK"] == "1" else 1), "UI clip mask sampler count")

    # SDF assertions: all 4 fragment variants distinct.
    psdf_frags = [p for p in by_id["stress_sdf"] if p.reflection["stage"] == "fragment"]
    check(len({p.record["spirvSha256"] for p in psdf_frags}) == 4, "SDF fragment matrix should have 4 distinct SPIR-V")

    # Compute assertions: workgroupSize matches WG_X, ReadOnlyStorageBuffer toggled by USE_READONLY_PARAMS.
    pcomp = by_id["stress_compute"]
    check(len({p.record["spirvSha256"] for p in pcomp}) == 4, "Compute matrix should have 4 distinct SPIR-V")
    for p in pcomp:
        check(p.es is None and p.record["glslEs300Sha256"] is None, "Compute should be SPIR-V only")
        defs = p.reflection["request"]["defines"]
        check(p.reflection["workgroupSize"] == [int(defs["WG_X"]), 1, 1], "Compute workgroupSize mismatch")
        g0, = p.reflection["groups"][0]["entries"]
        g2 = p.reflection["groups"][2]["entries"]
        g3, = p.reflection["groups"][3]["entries"]
        check(g0["type"] == "UniformBuffer" and g0["blockSize"] == 32 and g0["visibility"] == 4, "Compute SimUniforms")
        check(g3["type"] == "StorageBuffer" and g3["visibility"] == 4, "Compute RWStructuredBuffer")
        if defs["USE_READONLY_PARAMS"] == "1":
            check(len(g2) == 1 and g2[0]["type"] == "ReadOnlyStorageBuffer" and g2[0]["visibility"] == 4, "Compute RO SSBO")
        else:
            check(len(g2) == 0, "Compute RO SSBO leaked when disabled")

    # Cross-frontend Slang vs GLSL 450 strict parity on multi_group (Groups 0..3 + 1-tex-2-sampler).
    slang_vs = next(p for p in by_id["parity_slang"] if p.reflection["stage"] == "vertex")
    slang_fs = next(p for p in by_id["parity_slang"] if p.reflection["stage"] == "fragment")
    glsl_vs = next(p for p in by_id["parity_glsl"] if p.reflection["stage"] == "vertex")
    glsl_fs = next(p for p in by_id["parity_glsl"] if p.reflection["stage"] == "fragment")

    check(slang_vs.reflection["vertexLayout"] == glsl_vs.reflection["vertexLayout"], "Slang vs GLSL vertexLayout drift")
    check(
        strip_row_major_and_names(slang_vs.reflection["groups"])
        == strip_row_major_and_names(glsl_vs.reflection["groups"]),
        "Slang vs GLSL vertex group reflection drift",
    )
    check(
        strip_row_major_and_names(slang_fs.reflection["groups"])
        == strip_row_major_and_names(glsl_fs.reflection["groups"]),
        "Slang vs GLSL fragment group reflection drift",
    )
    check(
        pipeline_remap(slang_vs, slang_fs) == pipeline_remap(glsl_vs, glsl_fs),
        "Slang vs GLSL ES 300 pipeline_remap drift",
    )
    # Verify expected exact layout details on multi_group.
    merged_remap = pipeline_remap(slang_vs, slang_fs)
    check(
        [(b["group"], b["binding"], b["block"], b["uniformBlock"]) for b in merged_remap["uniformBlocks"]]
        == [
            (0, 0, "NovaBlock_0_0", 0),
            (1, 0, "NovaBlock_1_0", 1),
            (2, 0, "NovaBlock_2_0", 2),
            (3, 0, "NovaBlock_3_0", 3),
        ],
        f"unexpected multi_group UBO remap: {merged_remap}",
    )
    check(
        [(s["image"], s["sampler"], s["uniform"], s["textureUnit"]) for s in merged_remap["combinedSamplers"]]
        == [
            ([2, 1], [2, 2], "novaTex_2_1_2_2", 0),
            ([2, 1], [2, 3], "novaTex_2_1_2_3", 1),
        ],
        f"unexpected multi_group sampler remap: {merged_remap}",
    )

    # Deep include chain closure check: exactly 13 files, no comment decoys.
    expected_deep_deps = sorted([
        SHADERS_REL + "common/frame_ubo.slang",
        SHADERS_REL + "deep/diamond_common.slang",
        SHADERS_REL + "deep/entry.slang",
        SHADERS_REL + "deep/lvl01.slang",
        SHADERS_REL + "deep/sub1/lvl02.slang",
        SHADERS_REL + "deep/sub1/lvl03.slang",
        SHADERS_REL + "deep/sub1/sub2/lvl04.slang",
        SHADERS_REL + "deep/sub1/sub2/lvl05.slang",
        SHADERS_REL + "deep/sub1/sub2/sub3/lvl06.slang",
        SHADERS_REL + "deep/sub1/sub2/sub3/lvl07.slang",
        SHADERS_REL + "deep/sub1/sub2/sub3_alt/lvl08.slang",
        SHADERS_REL + "deep/sub1/sub2/sub3_alt/sub4/lvl09.slang",
        SHADERS_REL + "deep/sub1/sub2/sub3_alt/sub4/lvl10_leaf.slang",
    ])
    for p in by_id["stress_deep"]:
        deps = sorted(p.record["depDigests"].keys())
        check(deps == expected_deep_deps, f"deep include closure mismatch: {deps} != {expected_deep_deps}")
        for dep_path, sha in p.record["depDigests"].items():
            check(sha == digest((ROOT / dep_path).read_bytes()), f"depDigest SHA mismatch for {dep_path}")


def run_negative_suite(compiler, tools, alt_root, parity_glsl_vert_product):
    """Run 27 boundary & negative test cases and guarantee zero package pollution."""
    errors = {}
    neg = SHADERS_REL + "negative/"
    prior = tree(compiler.output)

    def assert_clean(case_name):
        check(tree(compiler.output) == prior, f"{case_name}: failure polluted output package")
        check(not list(compiler.output.glob(".stage-*")), f"{case_name}: leaked .stage-* directory")

    # A. Cyclic & Invalid #include + deep volatile macros (9 cases).
    include_cases = [
        (
            "cycle-self",
            "cycle",
            Request("neg_cycle", neg + "cycle_self.slang", "fragmentMain", "fragment"),
            (neg + "cycle_self.slang", 2, 10),
            (neg + "cycle_self.slang -> " + neg + "cycle_self.slang",),
        ),
        (
            "cycle-mutual-2",
            "cycle",
            Request("neg_cycle", neg + "cycle_a.slang", "fragmentMain", "fragment"),
            (neg + "cycle_b.slang", 3, 10),
            (neg + "cycle_a.slang -> " + neg + "cycle_b.slang -> " + neg + "cycle_a.slang",),
        ),
        (
            "cycle-deep-5",
            "cycle",
            Request("neg_cycle", neg + "deep_c0.slang", "fragmentMain", "fragment"),
            (neg + "deep_c4.slang", 3, 10),
            (
                " -> ".join(
                    [
                        neg + "deep_c0.slang",
                        neg + "deep_c1.slang",
                        neg + "deep_c2.slang",
                        neg + "deep_c3.slang",
                        neg + "deep_c4.slang",
                        neg + "deep_c1.slang",
                    ]
                ),
            ),
        ),
        (
            "include-missing",
            "include",
            Request("neg_inc", neg + "include_missing.slang", "fragmentMain", "fragment"),
            (neg + "include_missing.slang", 2, 10),
            ("missing or unreadable",),
        ),
        (
            "include-escape",
            "path",
            Request("neg_inc", neg + "include_escape.slang", "fragmentMain", "fragment"),
            None,
            ("escapes repository",),
        ),
        (
            "include-angle",
            "include",
            Request("neg_inc", neg + "include_angle.slang", "fragmentMain", "fragment"),
            (neg + "include_angle.slang", 2, 10),
            ("quoted relative include",),
        ),
        (
            "include-import",
            "include",
            Request("neg_inc", neg + "include_import.slang", "fragmentMain", "fragment"),
            (neg + "include_import.slang", 2, 1),
            ("only local #include",),
        ),
        (
            "volatile-deep-header",
            "volatile",
            Request("neg_vol", neg + "volatile_deep_entry.slang", "fragmentMain", "fragment"),
            (neg + "volatile_deep_leaf.slang", 4, 29),
            ("non-deterministic builtin",),
        ),
        (
            "volatile-define",
            "volatile",
            Request("neg_vol", SHADERS_REL + "matrix/canvas2d.slang", "fragmentMain", "fragment", ("STAMP=__DATE__",)),
            None,
            ("non-deterministic definition",),
        ),
    ]
    for name, code, req, pos, needles in include_cases:
        expect_failure(errors, name, lambda r=req: compiler.build([r]), code=code, position=pos, contains=needles)
        assert_clean(name)

    # B. Binding slot conflicts & Nova limits (9 cases).
    binding_cases = [
        (
            "conflict-slang-intra",
            "collision",
            [Request("neg_bind", neg + "conflict_slang_intra.slang", "fragmentMain", "fragment")],
            ("set=1 binding=2",),
        ),
        (
            "conflict-glsl-intra",
            "collision",
            [Request("neg_bind", neg + "conflict_glsl_intra.frag", "main", "fragment")],
            ("set=0 binding=1",),
        ),
        (
            "conflict-cross-stage-batch",
            "collision",
            [
                Request("neg_xstage", SHADERS_REL + "parity/multi_group.vert", "main", "vertex"),
                Request("neg_xstage", neg + "conflict_cross_stage.frag", "main", "fragment"),
            ],
            ("set=0 binding=0 pipeline conflict",),
        ),
        (
            "conflict-cross-stage-type",
            "collision",
            [
                Request("neg_xtype", SHADERS_REL + "parity/multi_group.vert", "main", "vertex"),
                Request("neg_xtype", neg + "conflict_cross_stage_type.frag", "main", "fragment"),
            ],
            ("set=0 binding=0 pipeline conflict",),
        ),
        (
            "conflict-cross-stage-incremental",
            "collision",
            # Reuses shader_id="parity_glsl" already published in compiler.output, colliding with its retained vertex peer!
            [Request("parity_glsl", neg + "conflict_cross_stage.frag", "main", "fragment")],
            ("set=0 binding=0 pipeline conflict",),
        ),
        (
            "limit-set4",
            "binding",
            [Request("neg_lim", neg + "limit_set4.slang", "fragmentMain", "fragment")],
            ("set=4 binding=0 exceeds Nova limits",),
        ),
        (
            "limit-bind16",
            "binding",
            [Request("neg_lim", neg + "limit_bind16.slang", "fragmentMain", "fragment")],
            ("set=0 binding=16 exceeds Nova limits",),
        ),
        (
            "desc-array-webgl2",
            "webgl2",
            [Request("neg_arr", neg + "desc_array_es.slang", "fragmentMain", "fragment", profiles=("glsl_es300",))],
            ("descriptor arrays",),
        ),
    ]
    for name, code, reqs, needles in binding_cases:
        expect_failure(errors, name, lambda rs=reqs: compiler.build(rs), code=code, contains=needles)
        assert_clean(name)

    # Same-stage duplicate visibility merge rejection in pipeline_layout.
    expect_failure(
        errors,
        "conflict-same-stage-visibility",
        lambda: pipeline_layout(parity_glsl_vert_product, parity_glsl_vert_product),
        code="collision",
        contains=("set=0 binding=0 pipeline conflict",),
    )

    # Verify desc_array_es.slang DOES succeed on spirv13-only (in an isolated temp output) with count == 2.
    with TemporaryDirectory(prefix="desc-arr-", dir=compiler.output.parent) as tmp_out:
        arr_prod, = Compiler(Path(tmp_out), alt_root, tools).build(
            [Request("pos_arr", neg + "desc_array_es.slang", "fragmentMain", "fragment", profiles=("spirv13",))]
        )
        tex_entry = arr_prod.reflection["groups"][2]["entries"][0]
        check(
            tex_entry["type"] == "SampledTexture" and tex_entry["count"] == 2 and arr_prod.es is None,
            f"unexpected spirv13 descriptor array reflection: {tex_entry}",
        )

    # C. PushConstant alignment, overlap, duplication & WebGL2 rejection (8 cases).
    # Note: glslangValidator emits both the exact alignment ERROR at line 4 and a follow-up
    # "Missing entry point" line when compilation fails, which toolchain.py maps to code="entry"
    # while preserving the exact alignment error text & line number.
    pc_cases = [
        (
            "pc-align-vec4",
            ("compile", "entry"),
            Request("neg_pc", neg + "pc_align_vec4.frag", "main", "fragment", profiles=("spirv13",)),
            None,
            (
                "pc_align_vec4.frag:4:",
                "must be a multiple of the member's alignment (layout offset = 4 | member alignment = 16)",
            ),
        ),
        (
            "pc-align-float",
            ("compile", "entry"),
            Request("neg_pc", neg + "pc_align_float.frag", "main", "fragment", profiles=("spirv13",)),
            None,
            (
                "pc_align_float.frag:4:",
                "must be a multiple of the member's alignment (layout offset = 2 | member alignment = 4)",
            ),
        ),
        (
            "pc-align-mat4",
            ("compile", "entry"),
            Request("neg_pc", neg + "pc_align_mat4.frag", "main", "fragment", profiles=("spirv13",)),
            None,
            (
                "pc_align_mat4.frag:4:",
                "must be a multiple of the member's alignment (layout offset = 8 | member alignment = 16)",
            ),
        ),
        (
            "pc-overlap-glsl",
            ("validation",),
            Request("neg_pc", neg + "pc_overlap_glsl.frag", "main", "fragment", profiles=("spirv13",)),
            None,
            ("overlaps previous member", "PushConstant"),
        ),
        (
            "pc-overlap-slang",
            ("validation",),
            Request("neg_pc", neg + "pc_overlap_slang.slang", "fragmentMain", "fragment", profiles=("spirv13",)),
            None,
            ("overlaps previous member", "PushConstant"),
        ),
        (
            "pc-double-glsl",
            ("compile",),
            Request("neg_pc", neg + "pc_double_glsl.frag", "main", "fragment", profiles=("spirv13",)),
            None,
            ("Only one push_constant block is allowed per stage",),
        ),
        (
            "pc-double-slang",
            ("compile",),
            Request("neg_pc", neg + "pc_double_slang.slang", "fragmentMain", "fragment", profiles=("spirv13",)),
            (neg + "pc_double_slang.slang", 8, 8),
            ("E39033", "more than one push-constant block"),
        ),
        (
            "pc-valid-slang-webgl2-reject",
            ("webgl2",),
            Request("neg_pc", neg + "pc_valid_slang.slang", "fragmentMain", "fragment", profiles=("glsl_es300",)),
            None,
            ("push constants",),
        ),
    ]
    for name, codes, req, pos, needles in pc_cases:
        expect_failure(
            errors, name, lambda r=req: compiler.build([r]), allowed_codes=codes, position=pos, contains=needles
        )
        assert_clean(name)

    # Verify pc_valid_slang.slang DOES succeed on spirv13-only with exact pushConstants layout reflection.
    with TemporaryDirectory(prefix="pc-valid-", dir=compiler.output.parent) as tmp_out:
        pc_prod, = Compiler(Path(tmp_out), alt_root, tools).build(
            [Request("pos_pc", neg + "pc_valid_slang.slang", "fragmentMain", "fragment", profiles=("spirv13",))]
        )
        push, = pc_prod.reflection["pushConstants"]
        check(
            (push["offset"], push["size"], push["visibility"]) == (16, 24, 2)
            and [(m["name"], m["type"], m["offset"], m["size"]) for m in push["members"]]
            == [("tint", "vec4", 16, 16), ("exposure", "float", 32, 4), ("flags", "uint", 36, 4)],
            f"unexpected Slang PushConstant reflection: {push}",
        )

    # D. Compute requesting WebGL2 ES 300 rejection (1 case).
    expect_failure(
        errors,
        "compute-webgl2-reject",
        lambda: compiler.build(
            [
                Request(
                    "neg_comp",
                    SHADERS_REL + "matrix/particle_sim.slang",
                    "computeMain",
                    "compute",
                    ("WG_X=8",),
                    profiles=("glsl_es300",),
                )
            ]
        ),
        code="webgl2",
        contains=("compute and storage",),
    )
    assert_clean("compute-webgl2-reject")

    return errors


def verify_tamper_resistance(source_pkg, tamper_dir):
    """Copy a published package and verify every single artifact/index tamper is rejected."""
    shutil.copytree(source_pkg, tamper_dir)
    index = strict_json_loads((tamper_dir / INDEX).read_bytes())
    shader_id = "parity_slang"
    variant_key = sorted(index["variants"][shader_id])[0]
    record = index["variants"][shader_id][variant_key]
    tamper_errors = {}

    for artifact in ("module.spv", "module.es", "reflection.json"):
        target = tamper_dir / "objects" / record["cacheKey"] / artifact
        original = target.read_bytes()
        target.write_bytes(original + b"\x00")
        expect_failure(
            tamper_errors,
            f"tamper-{artifact}",
            lambda: load_variant(tamper_dir, shader_id, variant_key),
            code="stale",
        )
        target.write_bytes(original)

    index_path = tamper_dir / INDEX
    orig_index = index_path.read_bytes()
    mutated = strict_json_loads(orig_index)
    mutated["variants"][shader_id][variant_key]["spirvSha256"] = "f" * 64
    index_path.write_bytes(canonical(mutated))
    expect_failure(
        tamper_errors,
        "tamper-index-digest",
        lambda: load_variant(tamper_dir, shader_id, variant_key),
        code="stale",
    )
    index_path.write_bytes(b"{corrupt json")
    expect_failure(
        tamper_errors,
        "tamper-index-corrupt",
        lambda: load_variant(tamper_dir, shader_id, variant_key),
        code="index",
    )
    index_path.write_bytes(orig_index)
    return tamper_errors


def exercise(output):
    t0 = time.perf_counter()
    output = validate_output_dir(output, ROOT)
    output.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(output):
        raise ValueError(f"--output must not be a symlink or NTFS junction: {output}")
    run = Path(mkdtemp(prefix="run-", dir=output))
    os.environ.update(TEMP=str(run), TMP=str(run), TMPDIR=str(run), PYTHONDONTWRITEBYTECODE="1")

    tools = Toolchain()
    requests = build_stress_requests()
    print(f"Run: {run}", flush=True)
    print(f"Toolchain: {tools.identity['versions']}", flush=True)
    print(f"Catalog size: {len(requests)} modules", flush=True)

    # Macro permutation equivalence check (different define order & default '=1' spelling).
    sample = requests[0]
    eq_a = normalize(replace(sample, defines=("BLEND_MODE=2", "USE_ALPHA_CLIP", "USE_PALETTE_TINT=0", "USE_SECOND_SAMPLER=1")))
    eq_b = normalize(replace(sample, defines=("USE_SECOND_SAMPLER=1", "USE_PALETTE_TINT=0", "USE_ALPHA_CLIP=1", "BLEND_MODE=2")))
    check(eq_a == eq_b, "macro permutation canonicalization mismatch")

    # Phase 1: Cold Clean Build A (canonical order from ROOT).
    t1 = time.perf_counter()
    comp_a = Compiler(run / "cold_a", ROOT, tools)
    prod_a = comp_a.build(requests, replace=True)
    cold_a_sec = round(time.perf_counter() - t1, 2)
    check(len(prod_a) == len(requests) and not any(p.cache_hit for p in prod_a), "incomplete cold build A")
    tree_a = tree(comp_a.output)
    index_sha_a = digest((comp_a.output / INDEX).read_bytes())
    tree_sha_a = digest(canonical(tree_a))
    print(f"[Phase 1] Cold Build A ({len(prod_a)} modules) in {cold_a_sec}s: index={index_sha_a}", flush=True)

    # Phase 2: Independent cross-target reflection consistency & domain semantic parity.
    t2 = time.perf_counter()
    refl_stats = verify_cross_target_reflection(tools, prod_a, run / "reflect_check")
    verify_domain_semantics_and_parity(prod_a)
    refl_sec = round(time.perf_counter() - t2, 2)
    print(
        f"[Phase 2] Cross-target reflection PASS in {refl_sec}s: "
        f"{refl_stats['modules']} SPIR-V, {refl_stats['esModules']} ES 300, {refl_stats['linkedPairs']} linked pairs",
        flush=True,
    )

    # Phase 3: Shuffled & Reversed Clean Cold Rebuilds from an alternate checkout root.
    alt_checkout = run / "alt_checkout"
    shutil.copytree(ROOT / SHADERS_REL, alt_checkout / SHADERS_REL)

    rng = random.Random(SHUFFLE_SEED)
    shuffled_reqs = []
    for req in requests:
        defs = list(req.defines)
        rng.shuffle(defs)
        shuffled_reqs.append(replace(req, defines=tuple(defs)))
    rng.shuffle(shuffled_reqs)

    t3 = time.perf_counter()
    comp_b = Compiler(run / "cold_b", alt_checkout, tools)
    prod_b = comp_b.build(shuffled_reqs, replace=True)
    cold_b_sec = round(time.perf_counter() - t3, 2)
    check(len(prod_b) == len(requests) and not any(p.cache_hit for p in prod_b), "unexpected cache hit in cold build B")
    tree_b = tree(comp_b.output)
    index_sha_b = digest((comp_b.output / INDEX).read_bytes())
    tree_sha_b = digest(canonical(tree_b))

    check(tree_a == tree_b, "two clean cold rebuilds (canonical vs shuffled+alt_root) produced different bytes!")
    check(index_sha_a == index_sha_b, "index SHA-256 differs across cold rebuilds!")
    check(tree_sha_a == tree_sha_b, "tree SHA-256 differs across cold rebuilds!")

    # Zero absolute path leakage across every single emitted artifact.
    forbidden_paths = []
    for loc in (ROOT, run, alt_checkout):
        forbidden_paths.extend([str(loc).encode(), loc.as_posix().encode()])
    for path in comp_a.output.rglob("*"):
        if path.is_file():
            blob = path.read_bytes()
            for needle in forbidden_paths:
                check(needle not in blob, f"absolute path {needle!r} leaked in {path}")

    # Warm cache hit verification in reversed order.
    warm = comp_a.build(list(reversed(requests)))
    check(all(p.cache_hit for p in warm) and tree(comp_a.output) == tree_a, "warm cache miss or drift")
    print(
        f"[Phase 3] Determinism PASS (cold_b={cold_b_sec}s shuffled seed={SHUFFLE_SEED}, alt_checkout): "
        f"treeSha256={tree_sha_a}",
        flush=True,
    )

    # Phase 4: Negative & Boundary Suite (27 cases) against cold_b (must leave cold_b byte-identical!).
    t5 = time.perf_counter()
    parity_glsl_vert = next(
        p for p in prod_a if p.record["shaderId"] == "parity_glsl" and p.reflection["stage"] == "vertex"
    )
    neg_errors = run_negative_suite(comp_b, tools, alt_checkout, parity_glsl_vert)
    neg_sec = round(time.perf_counter() - t5, 2)
    check(tree(comp_b.output) == tree_b, "negative suite modified cold_b")
    print(f"[Phase 4] Negative/Boundary Suite PASS in {neg_sec}s: {len(neg_errors)} refusals verified", flush=True)

    # Phase 5: Deep Depth-10 Leaf Header Mutation -> Partial Incremental Invalidation.
    t6 = time.perf_counter()
    leaf_rel = SHADERS_REL + "deep/sub1/sub2/sub3_alt/sub4/lvl10_leaf.slang"
    leaf_path = alt_checkout / leaf_rel
    old_leaf = leaf_path.read_bytes()
    leaf_path.write_bytes(old_leaf.replace(b"kLeafScale = 1.0;", b"kLeafScale = 2.0;"))

    deep_orig = next(p for p in prod_a if p.record["shaderId"] == "stress_deep" and p.reflection["stage"] == "fragment")
    deep_id = (comp_b.output, "stress_deep", deep_orig.record["variantKey"])
    stale_errors = {}
    expect_failure(
        stale_errors,
        "deep-leaf-stale-load",
        lambda: load_variant(*deep_id, root=alt_checkout),
        code="stale",
        contains=(leaf_rel,),
    )

    updated_b = comp_b.build(requests, replace=True)
    changed_variants = []
    hits = 0
    for before, after in zip(prod_a, updated_b, strict=True):
        depends_on_leaf = leaf_rel in before.record["depDigests"]
        check(after.cache_hit != depends_on_leaf, f"wrong cache_hit for {before.record['shaderId']}")
        check((before.record["cacheKey"] != after.record["cacheKey"]) == depends_on_leaf, "bad cacheKey invalidation")
        if depends_on_leaf:
            changed_variants.append(after.record["variantKey"])
        else:
            hits += 1
            check(before.record == after.record, "unrelated variant record changed after depth-10 leaf edit")
    check(len(changed_variants) == 2 and hits == len(requests) - 2, f"expected 2 misses / {len(requests)-2} hits")

    deep_new = next(p for p in updated_b if p.record["shaderId"] == "stress_deep" and p.reflection["stage"] == "fragment")
    check(
        deep_orig.spirv != deep_new.spirv and deep_orig.es != deep_new.es,
        "depth-10 leaf edit did not alter fragment SPIR-V/ES output",
    )
    expect_failure(
        stale_errors,
        "deep-leaf-old-digest-bind",
        lambda: bind_variant(*deep_id, deep_orig.record["reflectionSha256"]),
        code="stale",
    )
    bound = bind_variant(*deep_id, deep_new.record["reflectionSha256"], root=alt_checkout)
    check(bound.es == deep_new.es, "bind_variant returned unexpected ES payload")
    updated_index_sha = digest((comp_b.output / INDEX).read_bytes())
    inc_sec = round(time.perf_counter() - t6, 2)
    print(
        f"[Phase 5] Deep-10 Leaf Invalidation PASS in {inc_sec}s: {len(changed_variants)} misses / {hits} hits",
        flush=True,
    )

    # Phase 6: Tamper detection on copied package.
    tamper_errors = verify_tamper_resistance(comp_a.output, run / "tamper_check")
    total_sec = round(time.perf_counter() - t0, 2)

    all_refusals = {**neg_errors, **stale_errors, **tamper_errors}
    report = {
        "schema": 1,
        "suite": "tests/shader_stress",
        "toolchain": tools.identity,
        "shuffleSeed": SHUFFLE_SEED,
        "counts": {
            "totalModules": len(prod_a),
            "esModules": refl_stats["esModules"],
            "computeModules": len(prod_a) - refl_stats["esModules"],
            "linkedPairs": refl_stats["linkedPairs"],
            "refusals": len(all_refusals),
            "deepLeafMisses": len(changed_variants),
            "deepLeafHits": hits,
            "totalFilesInCleanTree": len(tree_a),
        },
        "timingsSec": {
            "coldBuildA": cold_a_sec,
            "reflectionCrossCheck": refl_sec,
            "coldBuildBShuffled": cold_b_sec,
            "negativeSuite": neg_sec,
            "deepLeafInvalidation": inc_sec,
            "total": total_sec,
        },
        "hashes": {
            "cleanIndexSha256": index_sha_a,
            "cleanTreeSha256": tree_sha_a,
            "coldBShuffledIndexSha256": index_sha_b,
            "coldBShuffledTreeSha256": tree_sha_b,
            "updatedAfterLeafEditIndexSha256": updated_index_sha,
            "deepFragBeforeSpirvSha256": deep_orig.record["spirvSha256"],
            "deepFragBeforeEsSha256": deep_orig.record["glslEs300Sha256"],
            "deepFragAfterSpirvSha256": deep_new.record["spirvSha256"],
            "deepFragAfterEsSha256": deep_new.record["glslEs300Sha256"],
        },
        "refusals": all_refusals,
    }
    report_bytes = canonical(report)
    strict_json_loads(report_bytes)
    (run / "report.json").write_bytes(report_bytes)
    latest_bytes = canonical({"directory": run.name, "report": report})
    strict_json_loads(latest_bytes)
    (output / "latest.json").write_bytes(latest_bytes)
    print(
        f"PASS shader_stress in {total_sec}s: {len(prod_a)} modules ({refl_stats['esModules']} ES 300, "
        f"{refl_stats['linkedPairs']} linked pairs), 2x cold builds (canonical vs shuffled+alt_root) SHA-256 identical, "
        f"{len(all_refusals)} refusals, {len(changed_variants)} misses / {hits} hits",
        flush=True,
    )
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parsed_args = parser.parse_args()
    try:
        validated_output = validate_output_dir(parsed_args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    exercise(validated_output)
