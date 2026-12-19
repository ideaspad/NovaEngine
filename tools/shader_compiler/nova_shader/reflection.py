"""Map SPIR-V reflection to Nova's four BindGroupLayoutDesc groups."""
from .request import ShaderError, canonical, digest

TYPES = {"ubos": "UniformBuffer", "ssbos": "StorageBuffer", "separate_images": "SampledTexture",
         "separate_samplers": "Sampler", "images": "StorageTexture"}
VISIBILITY = {"vertex": 1, "fragment": 2, "compute": 4}
FORMATS = {"float": ("Float32", 4), "vec2": ("Float32x2", 8), "vec3": ("Float32x3", 12),
           "vec4": ("Float32x4", 16), "uint": ("Uint32", 4), "uvec2": ("Uint32x2", 8),
           "uvec3": ("Uint32x3", 12), "uvec4": ("Uint32x4", 16)}

V2_INPUT_TYPES = {
    "float": ("f32", 1),
    "vec2": ("f32", 2),
    "vec3": ("f32", 3),
    "vec4": ("f32", 4),
    "uint": ("u32", 1),
    "uvec2": ("u32", 2),
    "uvec3": ("u32", 3),
    "uvec4": ("u32", 4),
}

UNIFIED_VERTEX_FORMATS = {
    # format -> (expected_vs_scalar, components, byte_size, normalized)
    "Float32": ("f32", 1, 4, False),
    "Float32x2": ("f32", 2, 8, False),
    "Float32x3": ("f32", 3, 12, False),
    "Float32x4": ("f32", 4, 16, False),
    "Unorm8x4": ("f32", 4, 4, True),
    "Uint8x4": ("u32", 4, 4, False),
    "Uint16x2": ("u32", 2, 4, False),
    "Uint16x4": ("u32", 4, 8, False),
    "Uint32": ("u32", 1, 4, False),
}

UNIFIED_RESOURCE_KINDS = (
    "buffer",
    "texture",
    "sampler",
    "storage_buffer_ro",
    "storage_buffer_rw",
    "storage_texture_ro",
    "storage_texture_rw",
)

UNIFIED_STORAGE_KINDS = frozenset({
    "storage_buffer_ro",
    "storage_buffer_rw",
    "storage_texture_ro",
    "storage_texture_rw",
})

UNIFIED_WRITABLE_KINDS = frozenset({
    "storage_buffer_rw",
    "storage_texture_rw",
})

UNIFIED_ACCESS_BY_KIND = {
    "buffer": "uniform_read",
    "texture": "sampled_read",
    "sampler": "sampler",
    "storage_buffer_ro": "storage_read",
    "storage_buffer_rw": "storage_read_write",
    "storage_texture_ro": "storage_read",
    "storage_texture_rw": "storage_read_write",
}

_LEGACY_TO_UNIFIED_KIND = {
    "UniformBuffer": "buffer",
    "SampledTexture": "texture",
    "Sampler": "sampler",
    "ReadOnlyStorageBuffer": "storage_buffer_ro",
    "StorageBuffer": "storage_buffer_rw",
    "ReadOnlyStorageTexture": "storage_texture_ro",
    "StorageTexture": "storage_texture_rw",
}

MAX_WORKGROUP_AXIS = 1024
MAX_WORKGROUP_INVOCATIONS = 1024
APPLE3_MAX_THREADS_PER_THREADGROUP = 512
APPLE4_MAX_THREADS_PER_THREADGROUP = 1024
APPLE3_MAX_THREADGROUP_MEMORY_BYTES = 16384
APPLE4_MAX_THREADGROUP_MEMORY_BYTES = 32768


def validate_metal_compute_limits(
    workgroup_size,
    shared_memory_bytes=0,
    *,
    max_threads_per_threadgroup=APPLE4_MAX_THREADS_PER_THREADGROUP,
    max_threadgroup_memory_bytes=APPLE4_MAX_THREADGROUP_MEMORY_BYTES,
    source="<reflection>",
):
    """Validate Metal compute threadgroup size and threadgroup memory against family/pipeline caps."""
    if not isinstance(workgroup_size, (list, tuple)) or len(workgroup_size) != 3:
        raise ShaderError("shader_stage", "compute stage missing 3D workgroupSize [x,y,z]", source)
    if any(type(v) is not int or v <= 0 or v > MAX_WORKGROUP_AXIS for v in workgroup_size):
        raise ShaderError("shader_stage", f"invalid compute workgroupSize {workgroup_size!r}", source)
    invocations = workgroup_size[0] * workgroup_size[1] * workgroup_size[2]
    if invocations > max_threads_per_threadgroup:
        raise ShaderError(
            "shader_stage",
            f"Metal compute threadgroup invocations {invocations} exceed limit {max_threads_per_threadgroup}",
            source,
        )
    if type(shared_memory_bytes) is not int or shared_memory_bytes < 0 or shared_memory_bytes > max_threadgroup_memory_bytes:
        raise ShaderError(
            "shader_stage",
            f"Metal compute threadgroup memory {shared_memory_bytes!r} exceeds limit {max_threadgroup_memory_bytes}",
            source,
        )
    return [int(workgroup_size[0]), int(workgroup_size[1]), int(workgroup_size[2])]

_SCALAR_VEC_MAT_MAP = {
    "float": ("f32", 1, 1),
    "vec2": ("f32", 2, 1),
    "vec3": ("f32", 3, 1),
    "vec4": ("f32", 4, 1),
    "int": ("i32", 1, 1),
    "ivec2": ("i32", 2, 1),
    "ivec3": ("i32", 3, 1),
    "ivec4": ("i32", 4, 1),
    "uint": ("u32", 1, 1),
    "uvec2": ("u32", 2, 1),
    "uvec3": ("u32", 3, 1),
    "uvec4": ("u32", 4, 1),
    "mat2": ("f32", 2, 2),
    "mat3": ("f32", 3, 3),
    "mat4": ("f32", 4, 4),
    "mat2x2": ("f32", 2, 2),
    "mat2x3": ("f32", 3, 2),
    "mat2x4": ("f32", 4, 2),
    "mat3x2": ("f32", 2, 3),
    "mat3x3": ("f32", 3, 3),
    "mat3x4": ("f32", 4, 3),
    "mat4x2": ("f32", 2, 4),
    "mat4x3": ("f32", 3, 4),
    "mat4x4": ("f32", 4, 4),
}


MAX_UBO_NESTING_DEPTH = 16
MAX_UBO_FLATTENED_MEMBERS = 1024
MAX_UBO_STRUCT_ARRAY_COUNT = 256


def _flatten_v2_members(
    members_list,
    *,
    prefix="",
    base_offset=0,
    source="<reflection>",
    depth=0,
    budget=None,
    allow_runtime_array=False,
):
    """Flatten nested UBO/SSBO struct members and multi-dim arrays into SHADER_PACKAGE.md §3 tuples."""
    if depth > MAX_UBO_NESTING_DEPTH:
        raise ShaderError("shader_stage", f"UBO struct nesting depth exceeds {MAX_UBO_NESTING_DEPTH}", source)
    if budget is None:
        budget = [0]
    flat = []
    for member in members_list:
        full_name = f"{prefix}.{member['name']}" if prefix else member["name"]
        abs_offset = base_offset + int(member["offset"])
        nested = member.get("members")
        element_type = member.get("elementType")
        if nested and not element_type:
            arr = member.get("array", [])
            if arr:
                if allow_runtime_array and arr == [0]:
                    # Runtime-sized struct array in SSBO (OpTypeRuntimeArray): describe element 0 layout.
                    flat.extend(_flatten_v2_members(
                        nested,
                        prefix=f"{full_name}[0]",
                        base_offset=abs_offset,
                        source=source,
                        depth=depth + 1,
                        budget=budget,
                        allow_runtime_array=False,
                    ))
                    continue
                count = 1
                for dim in arr:
                    if int(dim) < 1:
                        raise ShaderError("shader_stage", f"invalid array dim in {full_name}", source)
                    count *= int(dim)
                    if count > MAX_UBO_STRUCT_ARRAY_COUNT:
                        raise ShaderError("shader_stage", f"UBO struct array count exceeds {MAX_UBO_STRUCT_ARRAY_COUNT} in {full_name}", source)
                stride = int(member.get("arrayStride", 0))
                if count > 1 and stride <= 0:
                    raise ShaderError("shader_stage", f"missing arrayStride for struct array {full_name}", source)
                for i in range(count):
                    flat.extend(_flatten_v2_members(
                        nested,
                        prefix=f"{full_name}[{i}]",
                        base_offset=abs_offset + i * stride,
                        source=source,
                        depth=depth + 1,
                        budget=budget,
                        allow_runtime_array=False,
                    ))
            else:
                flat.extend(_flatten_v2_members(
                    nested,
                    prefix=full_name,
                    base_offset=abs_offset,
                    source=source,
                    depth=depth + 1,
                    budget=budget,
                    allow_runtime_array=False,
                ))
            continue

        budget[0] += 1
        if budget[0] > MAX_UBO_FLATTENED_MEMBERS:
            raise ShaderError("shader_stage", f"flattened UBO member count exceeds {MAX_UBO_FLATTENED_MEMBERS}", source)

        typ_name = element_type or member["type"]
        if typ_name not in _SCALAR_VEC_MAT_MAP:
            raise ShaderError("shader_stage", f"unsupported UBO member type {typ_name!r} for {full_name}", source)
        scalar, rows, cols = _SCALAR_VEC_MAT_MAP[typ_name]
        is_matrix = cols > 1
        matrix_stride = int(member.get("matrixStride", 0)) if is_matrix else 0
        row_major = bool(member.get("rowMajor", False)) if is_matrix else False
        member_size = int(member["size"])
        elem_min = (matrix_stride * (rows if row_major else cols)) if is_matrix else (4 * rows * cols)
        arr = member.get("array", [])
        if arr:
            if allow_runtime_array and arr == [0]:
                # SPIR-V OpTypeRuntimeArray (RWStructuredBuffer<T>/StructuredBuffer<T>):
                # represent one canonical element slot with its reflected stride/size.
                count = 1
                array_stride = 0
                raw_stride = int(member.get("arrayStride", 0))
                member_size = max(member_size, raw_stride, elem_min)
            else:
                count = 1
                for dim in arr:
                    if int(dim) < 1:
                        raise ShaderError("shader_stage", f"invalid array dim in {full_name}", source)
                    count *= int(dim)
                if count == 1:
                    array_stride = 0
                elif len(arr) == 1:
                    array_stride = int(member.get("arrayStride", 0))
                else:
                    if member_size % count != 0:
                        raise ShaderError("shader_stage", f"non-uniform multi-dimensional array stride in {full_name}", source)
                    flattened_stride = member_size // count
                    if flattened_stride < elem_min:
                        raise ShaderError("shader_stage", f"flattened multi-dimensional array stride too small in {full_name}", source)
                    array_stride = flattened_stride
        else:
            count = 1
            array_stride = 0
        flat.append([
            full_name,
            scalar,
            rows,
            cols,
            abs_offset,
            member_size,
            count,
            array_stride,
            matrix_stride,
            row_major,
        ])
    flat.sort(key=lambda item: item[4])
    return flat


def reflect_to_v2(legacy_reflection, *, target, backend_type):
    """Convert compiler reflection output to SHADER_PACKAGE.md §3 reflection object."""
    stage = legacy_reflection["stage"]
    source = legacy_reflection.get("request", {}).get("source", "<reflection>")
    if stage not in ("vertex", "fragment"):
        raise ShaderError("shader_stage", f"SHADER_PACKAGE v2 supports vertex/fragment stages, got {stage!r}", source)
    if legacy_reflection.get("pushConstants"):
        raise ShaderError("shader_stage", "2D baseline v2 rejects push constants", source)

    inputs = []
    if stage == "vertex":
        for attr in sorted(legacy_reflection["vertexLayout"]["attributes"], key=lambda a: a["location"]):
            t = attr["type"]
            if t not in V2_INPUT_TYPES:
                raise ShaderError("shader_stage", f"unsupported v2 vertex input type {t!r}", source)
            scalar, comps = V2_INPUT_TYPES[t]
            inputs.append([int(attr["location"]), scalar, comps])

    is_essl = (target, backend_type) in (("web", "WebGL2"), ("android", "GLES3"))
    remap = legacy_reflection.get("backendBindingRemap") or {}
    essl_block_names = {(int(b["group"]), int(b["binding"])): str(b["block"]) for b in remap.get("uniformBlocks", [])}

    resources = []
    blocks = []
    kind_map = {"UniformBuffer": "buffer", "SampledTexture": "texture", "Sampler": "sampler"}
    for grp in legacy_reflection["groups"]:
        g_idx = int(grp["group"])
        for entry in grp["entries"]:
            b_idx = int(entry["binding"])
            if entry.get("count", 1) != 1:
                raise ShaderError("shader_stage", f"unexpanded resource array at ({g_idx},{b_idx})", source)
            kind = kind_map.get(entry["type"])
            if kind is None:
                raise ShaderError("shader_stage", f"unsupported 2D resource kind {entry['type']!r}", source)
            if kind == "buffer":
                flat_members = _flatten_v2_members(entry.get("members", []), source=source)
                resources.append([g_idx, b_idx, "buffer", int(entry["blockSize"]), flat_members])
                block_name = essl_block_names[(g_idx, b_idx)] if is_essl else str(entry["name"])
                blocks.append([g_idx, b_idx, block_name, False])
            else:
                resources.append([g_idx, b_idx, kind, 0, []])

    resources.sort(key=lambda r: (r[0], r[1]))
    blocks.sort(key=lambda b: (b[0], b[1]))

    pairs = []
    seen_pairs = set()
    raw_pairs = (
        remap.get("combinedSamplers", [])
        if is_essl
        else (legacy_reflection.get("combinedSamplerPairs") or remap.get("combinedSamplers", []))
    )
    for p in raw_pairs:
        ig, ib = int(p["image"][0]), int(p["image"][1])
        sg, sb = int(p["sampler"][0]), int(p["sampler"][1])
        key = (ig, ib, sg, sb)
        if key in seen_pairs:
            continue
        seen_pairs.add(key)
        name = str(p["uniform"]) if is_essl else ""
        pairs.append([ig, ib, sg, sb, name, False])
    pairs.sort(key=lambda item: (item[0], item[1], item[2], item[3]))

    metal = []
    if (target, backend_type) == ("ios", "Metal"):
        from .metal_bundle import metal_bindings
        metal = metal_bindings(resources, stage)

    return {
        "layout": {"inputs": inputs, "resources": resources},
        "blocks": blocks,
        "pairs": pairs,
        "metalBindings": metal,
    }


def validate_stage_varying_interface(vs_reflection, fs_reflection):
    """Validate offline VS->FS varying locations and types when stageInterface metadata is present."""
    vs_if = vs_reflection.get("stageInterface")
    fs_if = fs_reflection.get("stageInterface")
    if not vs_if or not fs_if:
        return
    vs_outs = {int(item["location"]): str(item["type"]) for item in vs_if.get("outputs", []) if "location" in item}
    for item in fs_if.get("inputs", []):
        if "location" not in item:
            continue
        loc = int(item["location"])
        typ = str(item["type"])
        if loc not in vs_outs:
            raise ShaderError("shader_program", f"FS varying input location={loc} ({typ}) is not emitted by VS")
        if vs_outs[loc] != typ:
            raise ShaderError(
                "shader_program",
                f"VS/FS varying type mismatch at location={loc}: VS emits {vs_outs[loc]!r}, FS expects {typ!r}",
            )


def validate_vertex_layout_against_inputs(
    vertex_layout,
    vs_inputs,
    *,
    allow_overlap=False,
    source="<reflection>",
):
    """Validate an explicit multi-stream vertexLayout against reflected VS inputs.

    Enforces exact location coverage, stride/offset bounds, scalar type (no float<->u32
    coercion), component count, and optional non-overlapping attribute intervals per slot.
    Never infers offsets from single-stream tight packing (particle-analytic.md §1).
    """
    if not isinstance(vertex_layout, dict):
        raise ShaderError("shader_pipeline", "vertexLayout must be a JSON object", source)
    buffers = vertex_layout.get("buffers")
    attrs = vertex_layout.get("attributes")
    if not isinstance(buffers, list) or not isinstance(attrs, list):
        raise ShaderError("shader_pipeline", "vertexLayout must contain buffers and attributes arrays", source)

    strides_by_slot = {}
    per_instance_slots = []
    per_vertex_slots = []
    prev_slot = -1
    for idx, buf in enumerate(buffers):
        if not isinstance(buf, (list, tuple)) or len(buf) != 3:
            raise ShaderError("shader_pipeline", f"invalid vertex buffer entry at index {idx}", source)
        slot, stride, per_instance = buf
        if type(slot) is not int or not (0 <= slot < 8):
            raise ShaderError("shader_pipeline", f"vertex buffer slot {slot!r} out of range 0..7", source)
        if slot <= prev_slot:
            raise ShaderError("shader_pipeline", f"vertex buffer slots must be strictly ascending (slot={slot})", source)
        if type(stride) is not int or stride <= 0 or stride > 4096 or (stride % 4) != 0:
            raise ShaderError("shader_pipeline", f"invalid vertex buffer stride {stride!r} for slot {slot} (must be 4-byte aligned in 4..4096)", source)
        if type(per_instance) is not bool:
            raise ShaderError("shader_pipeline", f"perInstance must be boolean for slot {slot}", source)
        strides_by_slot[slot] = stride
        (per_instance_slots if per_instance else per_vertex_slots).append(slot)
        prev_slot = slot

    attr_by_loc = {}
    slot_ranges = {}
    integer_attrs = 0
    prev_loc = -1
    for idx, attr in enumerate(attrs):
        if not isinstance(attr, (list, tuple)) or len(attr) != 4:
            raise ShaderError("shader_pipeline", f"invalid vertex attribute entry at index {idx}", source)
        loc, slot, fmt, offset = attr
        if type(loc) is not int or not (0 <= loc < 16):
            raise ShaderError("shader_pipeline", f"vertex attribute location {loc!r} out of range 0..15", source)
        if loc <= prev_loc:
            raise ShaderError("shader_pipeline", f"vertex attribute locations must be strictly ascending (loc={loc})", source)
        if type(slot) is not int or slot not in strides_by_slot:
            raise ShaderError("shader_pipeline", f"vertex attribute location {loc} references undeclared buffer slot {slot!r}", source)
        if fmt not in UNIFIED_VERTEX_FORMATS:
            raise ShaderError("shader_pipeline", f"unsupported vertex attribute format {fmt!r} at location {loc}", source)
        if type(offset) is not int or offset < 0:
            raise ShaderError("shader_pipeline", f"invalid negative/non-int offset {offset!r} at location {loc}", source)
        exp_scalar, comps, byte_size, _normalized = UNIFIED_VERTEX_FORMATS[fmt]
        attr_align = 2 if fmt in ("Uint16x2", "Uint16x4") else 4
        if (offset % attr_align) != 0:
            raise ShaderError(
                "shader_pipeline",
                f"vertex attribute location {loc} offset {offset} is misaligned for {fmt} (requires {attr_align}-byte alignment)",
                source,
            )
        stride = strides_by_slot[slot]
        if offset + byte_size > stride:
            raise ShaderError(
                "shader_pipeline",
                f"vertex attribute location {loc} range [{offset},{offset + byte_size}) exceeds slot {slot} stride {stride}",
                source,
            )
        if not allow_overlap:
            for prev_start, prev_end, other_loc in slot_ranges.get(slot, ()):
                if not (offset + byte_size <= prev_start or prev_end <= offset):
                    raise ShaderError(
                        "shader_pipeline",
                        f"vertex attribute location {loc} [{offset},{offset + byte_size}) overlaps location {other_loc} "
                        f"[{prev_start},{prev_end}) in buffer slot {slot}",
                        source,
                    )
        slot_ranges.setdefault(slot, []).append((offset, offset + byte_size, loc))
        if exp_scalar == "u32":
            integer_attrs += 1
        attr_by_loc[loc] = (exp_scalar, comps, fmt, slot, offset)
        prev_loc = loc

    unused_slots = sorted(set(strides_by_slot) - set(slot_ranges))
    if unused_slots:
        raise ShaderError(
            "shader_pipeline",
            f"unused vertex buffer slot(s) declared without attributes: {unused_slots}",
            source,
        )

    expected_by_loc = {}
    for inp in vs_inputs:
        if not isinstance(inp, (list, tuple)) or len(inp) != 3:
            raise ShaderError("shader_stage", f"invalid VS reflection input {inp!r}", source)
        loc, scalar, comps = inp
        expected_by_loc[int(loc)] = (str(scalar), int(comps))

    missing = sorted(set(expected_by_loc) - set(attr_by_loc))
    extra = sorted(set(attr_by_loc) - set(expected_by_loc))
    if missing or extra:
        raise ShaderError(
            "shader_pipeline",
            f"vertexLayout active locations mismatch VS inputs (missing={missing}, extra={extra})",
            source,
        )
    for loc, (exp_scalar, exp_comps) in sorted(expected_by_loc.items()):
        act_scalar, act_comps, fmt, slot, offset = attr_by_loc[loc]
        if act_scalar != exp_scalar:
            raise ShaderError(
                "shader_pipeline",
                f"vertex attribute location {loc} (slot={slot}, offset={offset}, format={fmt}) scalar mismatch: "
                f"expected {exp_scalar!r}, got {act_scalar!r}",
                source,
            )
        if act_comps != exp_comps:
            raise ShaderError(
                "shader_pipeline",
                f"vertex attribute location {loc} (slot={slot}, offset={offset}, format={fmt}) component mismatch: "
                f"expected {exp_comps}, got {act_comps}",
                source,
            )

    return {
        "bufferCount": len(buffers),
        "attributeCount": len(attrs),
        "integerAttributeCount": integer_attrs,
        "perVertexBufferSlots": per_vertex_slots,
        "perInstanceBufferSlots": per_instance_slots,
        "stridesBySlot": strides_by_slot,
    }


def validate_compute_graphics_shared_layout(compute_binding, graphics_binding, *, source="<reflection>"):
    """Cross-check a compute-written storage layout against a graphics VS read-end layout field-by-field.

    Per docs/architecture/presentation/material.md §3 and particle-compute.md §2, matching total
    byte size alone is insufficient: elementStride, alignment, minByteSize/visibleRange, and every
    member's (name, scalar, rows, columns, offset, size, count, arrayStride, matrixStride, rowMajor)
    must agree.
    """
    if not isinstance(compute_binding, dict) or not isinstance(graphics_binding, dict):
        raise ShaderError("shader_program", "shared layout bindings must be dicts", source)
    if compute_binding.get("access") != "storage_read_write":
        raise ShaderError(
            "shader_program",
            f"compute producer binding must have storage_read_write access, got {compute_binding.get('access')!r}",
            source,
        )
    gfx_access = graphics_binding.get("access")
    if gfx_access not in ("storage_read", "vertex_read", "uniform_read"):
        raise ShaderError(
            "shader_program",
            f"graphics consumer binding must be read-only (storage_read/vertex_read/uniform_read), got {gfx_access!r}",
            source,
        )

    c_stride = compute_binding.get("elementStride", 0)
    g_stride = graphics_binding.get("elementStride", 0)
    if type(c_stride) is not int or type(g_stride) is not int or c_stride <= 0 or c_stride != g_stride:
        raise ShaderError(
            "shader_program",
            f"compute/graphics shared layout elementStride mismatch: compute={c_stride!r}, graphics={g_stride!r}",
            source,
        )

    c_min = compute_binding.get("minByteSize", 0)
    g_min = graphics_binding.get("minByteSize", 0)
    if type(c_min) is not int or type(g_min) is not int or c_min <= 0 or g_min <= 0 or g_min > c_min:
        raise ShaderError(
            "shader_program",
            f"compute/graphics shared layout minByteSize incompatible: compute={c_min!r}, graphics={g_min!r}",
            source,
        )

    c_vis = compute_binding.get("visibleRange")
    g_vis = graphics_binding.get("visibleRange")
    if c_vis is not None or g_vis is not None:
        if (not isinstance(c_vis, (list, tuple)) or not isinstance(g_vis, (list, tuple))
                or len(c_vis) != 2 or len(g_vis) != 2):
            raise ShaderError("shader_program", "visibleRange must be [offset, byteSize]", source)
        c_off, c_len = c_vis
        g_off, g_len = g_vis
        if (any(type(v) is not int or v < 0 for v in (c_off, c_len, g_off, g_len))
                or g_off < c_off or (g_off + g_len) > (c_off + c_len) or g_len == 0):
            raise ShaderError(
                "shader_program",
                f"graphics visibleRange {list(g_vis)} exceeds compute written range {list(c_vis)}",
                source,
            )

    c_members = compute_binding.get("members") or []
    g_members = graphics_binding.get("members") or []
    if not c_members or not g_members:
        raise ShaderError("shader_program", "compute/graphics shared layout requires explicit member lists", source)
    if len(c_members) != len(g_members):
        raise ShaderError(
            "shader_program",
            f"compute/graphics shared layout member count mismatch: compute={len(c_members)}, graphics={len(g_members)}",
            source,
        )
    for idx, (cm, gm) in enumerate(zip(c_members, g_members)):
        if list(cm) != list(gm):
            raise ShaderError(
                "shader_program",
                f"compute/graphics shared layout member[{idx}] mismatch: compute={cm!r} vs graphics={gm!r}",
                source,
            )


def _compute_canonical_physical_slot(kind, group, binding, stage, counters):
    """Deterministic physical slot assignment for unified binding tables."""
    if stage == "compute":
        slot = counters.get(kind, 0)
        counters[kind] = slot + 1
        return slot
    return group * 16 + binding


def reflect_to_unified(
    legacy_reflection,
    *,
    target,
    backend_type,
    allow_storage=True,
):
    """Convert compiler reflection to unified v3 reflection supporting graphics + compute stages.

    Preserves full v2 reflection shape for vertex/fragment stages while adding:
    - Extended storage resource kinds (storage_buffer_ro/rw, storage_texture_ro/rw)
    - Detailed binding descriptors (access, stages, alignment, minByteSize, elementStride, physicalSlot)
    - Compute stage workgroupSize, sharedMemoryBytes, and requiredCapabilities
    - Fail-closed rejection of compute/storage on WebGL2 and Android GLES3.
    """
    stage = legacy_reflection["stage"]
    source = legacy_reflection.get("request", {}).get("source", "<reflection>")
    if stage not in ("vertex", "fragment", "compute"):
        raise ShaderError("shader_stage", f"unsupported unified stage {stage!r}", source)
    if legacy_reflection.get("pushConstants"):
        raise ShaderError("shader_stage", "unified presentation container rejects push constants", source)

    is_essl = (target, backend_type) in (("web", "WebGL2"), ("android", "GLES3"))
    if stage == "compute" and is_essl:
        raise ShaderError("shader_target", f"compute stage is forbidden on ({target}, {backend_type})", source)

    stage_bit = VISIBILITY[stage]
    inputs = []
    if stage == "vertex":
        for attr in sorted(legacy_reflection["vertexLayout"]["attributes"], key=lambda a: a["location"]):
            t = attr["type"]
            if t not in V2_INPUT_TYPES:
                raise ShaderError("shader_stage", f"unsupported vertex input type {t!r}", source)
            scalar, comps = V2_INPUT_TYPES[t]
            inputs.append([int(attr["location"]), scalar, comps])
    elif stage == "compute" and legacy_reflection.get("vertexLayout", {}).get("attributes"):
        raise ShaderError("shader_stage", "compute stage must not declare vertex inputs", source)

    workgroup_size = None
    shared_memory_bytes = 0
    required_capabilities = []
    if stage == "compute":
        wg = legacy_reflection.get("workgroupSize")
        if not isinstance(wg, (list, tuple)) or len(wg) != 3:
            raise ShaderError("shader_stage", "compute stage missing 3D workgroupSize [x,y,z]", source)
        if any(type(v) is not int or v <= 0 or v > MAX_WORKGROUP_AXIS for v in wg):
            raise ShaderError("shader_stage", f"invalid compute workgroupSize {wg!r}", source)
        if wg[0] * wg[1] * wg[2] > MAX_WORKGROUP_INVOCATIONS:
            raise ShaderError(
                "shader_stage",
                f"compute workgroup invocations {wg[0] * wg[1] * wg[2]} exceed {MAX_WORKGROUP_INVOCATIONS}",
                source,
            )
        workgroup_size = [int(wg[0]), int(wg[1]), int(wg[2])]
        shared_memory_bytes = legacy_reflection.get("sharedMemoryBytes", 0)
        if type(shared_memory_bytes) is not int or shared_memory_bytes < 0 or shared_memory_bytes > 65536:
            raise ShaderError("shader_stage", f"invalid sharedMemoryBytes {shared_memory_bytes!r}", source)
        raw_caps = legacy_reflection.get("requiredCapabilities") or ["Compute"]
        if not isinstance(raw_caps, (list, tuple)):
            raise ShaderError("shader_schema", "requiredCapabilities must be a list of strings", source)
        required_capabilities = sorted({str(c) for c in raw_caps})

    remap = legacy_reflection.get("backendBindingRemap") or {}
    essl_block_names = {(int(b["group"]), int(b["binding"])): str(b["block"]) for b in remap.get("uniformBlocks", [])}

    resources = []
    blocks = []
    bindings = []
    slot_counters = {}
    seen_slots = set()
    explicit_phys_slots = set()
    has_storage_buffer = False
    has_storage_texture = False
    for grp in legacy_reflection["groups"]:
        g_idx = int(grp["group"])
        for entry in grp["entries"]:
            b_idx = int(entry["binding"])
            if not (0 <= g_idx < 4 and 0 <= b_idx < 16):
                raise ShaderError("shader_stage", f"resource slot ({g_idx},{b_idx}) out of Nova bounds", source)
            if (g_idx, b_idx) in seen_slots:
                raise ShaderError("shader_stage", f"duplicate resource slot ({g_idx},{b_idx})", source)
            seen_slots.add((g_idx, b_idx))
            if entry.get("count", 1) != 1:
                raise ShaderError("shader_stage", f"unexpanded resource array at ({g_idx},{b_idx})", source)
            kind = _LEGACY_TO_UNIFIED_KIND.get(entry["type"])
            if kind is None:
                raise ShaderError("shader_stage", f"unsupported unified resource kind {entry['type']!r}", source)
            if kind in UNIFIED_STORAGE_KINDS:
                if is_essl or not allow_storage:
                    raise ShaderError(
                        "shader_target",
                        f"storage resource {kind!r} at ({g_idx},{b_idx}) is forbidden on ({target}, {backend_type})",
                        source,
                    )
                if kind in UNIFIED_WRITABLE_KINDS and stage != "compute":
                    raise ShaderError(
                        "shader_stage",
                        f"writable storage resource {kind!r} at ({g_idx},{b_idx}) is only allowed in compute stage",
                        source,
                    )
                if kind in ("storage_buffer_ro", "storage_buffer_rw"):
                    has_storage_buffer = True
                else:
                    has_storage_texture = True
            access = UNIFIED_ACCESS_BY_KIND[kind]
            phys_slot = entry.get("physicalSlot")
            if phys_slot is None:
                phys_slot = _compute_canonical_physical_slot(kind, g_idx, b_idx, stage, slot_counters)
            else:
                explicit_phys_slots.add((g_idx, b_idx))
            if kind == "buffer":
                flat_members = _flatten_v2_members(entry.get("members", []), source=source)
                byte_size = int(entry["blockSize"])
                resources.append([g_idx, b_idx, "buffer", byte_size, flat_members])
                block_name = essl_block_names[(g_idx, b_idx)] if is_essl else str(entry["name"])
                blocks.append([g_idx, b_idx, block_name, False])
                bindings.append({
                    "group": g_idx,
                    "binding": b_idx,
                    "kind": kind,
                    "access": access,
                    "stages": stage_bit,
                    "alignment": int(entry.get("alignment", 16)),
                    "minByteSize": byte_size,
                    "elementStride": byte_size,
                    "physicalSlot": int(phys_slot),
                    "members": flat_members,
                })
            elif kind in ("storage_buffer_ro", "storage_buffer_rw"):
                flat_members = _flatten_v2_members(
                    entry.get("members", []), source=source, allow_runtime_array=True,
                )
                inferred_end = max((m[4] + m[5] for m in flat_members), default=0)
                byte_size = max(int(entry.get("blockSize", 0)), inferred_end)
                if byte_size <= 0:
                    raise ShaderError("shader_stage", f"storage buffer ({g_idx},{b_idx}) requires blockSize > 0", source)
                elem_stride = int(entry.get("elementStride", 0)) or byte_size
                if elem_stride <= 0:
                    raise ShaderError("shader_stage", f"storage buffer ({g_idx},{b_idx}) requires elementStride > 0", source)
                alignment = int(entry.get("alignment", 16))
                if alignment <= 0 or (alignment & (alignment - 1)) != 0:
                    raise ShaderError("shader_stage", f"storage buffer ({g_idx},{b_idx}) alignment must be power-of-2", source)
                resources.append([g_idx, b_idx, kind, byte_size, flat_members])
                bindings.append({
                    "group": g_idx,
                    "binding": b_idx,
                    "kind": kind,
                    "access": access,
                    "stages": stage_bit,
                    "alignment": alignment,
                    "minByteSize": byte_size,
                    "elementStride": elem_stride,
                    "physicalSlot": int(phys_slot),
                    "members": flat_members,
                })
            else:
                resources.append([g_idx, b_idx, kind, 0, []])
                bindings.append({
                    "group": g_idx,
                    "binding": b_idx,
                    "kind": kind,
                    "access": access,
                    "stages": stage_bit,
                    "alignment": 0,
                    "minByteSize": 0,
                    "elementStride": 0,
                    "physicalSlot": int(phys_slot),
                    "members": [],
                })

    if stage == "compute":
        caps = set(required_capabilities)
        if has_storage_buffer:
            caps.add("StorageBuffer")
        if has_storage_texture:
            caps.add("StorageTexture")
        required_capabilities = sorted(caps)

    resources.sort(key=lambda r: (r[0], r[1]))
    blocks.sort(key=lambda b: (b[0], b[1]))
    bindings.sort(key=lambda b: (b["group"], b["binding"]))

    pairs = []
    seen_pairs = set()
    raw_pairs = (
        remap.get("combinedSamplers", [])
        if is_essl
        else (legacy_reflection.get("combinedSamplerPairs") or remap.get("combinedSamplers", []))
    )
    for p in raw_pairs:
        ig, ib = int(p["image"][0]), int(p["image"][1])
        sg, sb = int(p["sampler"][0]), int(p["sampler"][1])
        key = (ig, ib, sg, sb)
        if key in seen_pairs:
            continue
        seen_pairs.add(key)
        name = str(p["uniform"]) if is_essl else ""
        pairs.append([ig, ib, sg, sb, name, False])
    pairs.sort(key=lambda item: (item[0], item[1], item[2], item[3]))

    metal = []
    if (target, backend_type) == ("ios", "Metal"):
        from .metal_bundle import metal_bindings
        metal = metal_bindings(resources, stage)
        metal_slot_by_key = {(row[0], row[1]): row[4] for row in metal}
        for binding_desc in bindings:
            slot_key = (binding_desc["group"], binding_desc["binding"])
            if slot_key not in explicit_phys_slots and slot_key in metal_slot_by_key:
                binding_desc["physicalSlot"] = metal_slot_by_key[slot_key]

    out = {
        "layout": {"inputs": inputs, "resources": resources},
        "blocks": blocks,
        "pairs": pairs,
        "metalBindings": metal,
        "bindings": bindings,
    }
    if stage == "compute":
        out["workgroupSize"] = workgroup_size
        out["sharedMemoryBytes"] = shared_memory_bytes
        out["requiredCapabilities"] = required_capabilities
    return out


def summarize_program_resources(vs_refl, fs_refl, *, static_curve_reads=0):
    """Summarize per-stage & total texture units, UBOs, storage slots, and static curve read upper bound."""
    vs_pairs = vs_refl.get("pairs", [])
    fs_pairs = fs_refl.get("pairs", [])
    combined_pairs = {(p[0], p[1], p[2], p[3]) for p in vs_pairs} | {(p[0], p[1], p[2], p[3]) for p in fs_pairs}
    vs_ubos = {(b[0], b[1]) for b in vs_refl.get("blocks", [])}
    fs_ubos = {(b[0], b[1]) for b in fs_refl.get("blocks", [])}
    vs_storage = sum(1 for r in vs_refl["layout"]["resources"] if r[2] in UNIFIED_STORAGE_KINDS)
    fs_storage = sum(1 for r in fs_refl["layout"]["resources"] if r[2] in UNIFIED_STORAGE_KINDS)
    int_inputs = sum(1 for inp in vs_refl["layout"]["inputs"] if inp[1] == "u32")
    return {
        "vsTextureUnits": len(vs_pairs),
        "fsTextureUnits": len(fs_pairs),
        "totalTextureUnits": len(combined_pairs),
        "vsUniformBlocks": len(vs_ubos),
        "fsUniformBlocks": len(fs_ubos),
        "totalUniformBlocks": len(vs_ubos | fs_ubos),
        "vsStorageResources": vs_storage,
        "fsStorageResources": fs_storage,
        "vertexInputCount": len(vs_refl["layout"]["inputs"]),
        "integerVertexInputCount": int_inputs,
        "staticCurveReadsUpperBound": int(static_curve_reads),
    }


def attributes(inputs, source):
    # SPIR-V only specifies location and type. Nova's default single-stream layout
    # is tightly packed in location order. Offsets are not guessed from source order.
    rows = []
    stride = 0
    for value in sorted(inputs, key=lambda v: v.get("location", -1)):
        loc = value.get("location")
        if (value["type"] not in FORMATS or "array" in value or loc is None or not 0 <= loc < 16
                or (rows and rows[-1]["location"] == loc)):
            raise ShaderError("vertex", f"unsupported or duplicate vertex input {value}", source)
        fmt, size = FORMATS[value["type"]]
        rows.append(dict(location=loc, bufferSlot=0, type=value["type"], format=fmt, offset=stride, byteSize=size))
        stride += size
    return dict(attributes=rows, buffers=[dict(slot=0, stride=stride, perInstance=False)] if rows else [])


def reflect(request, raw, cross):
    stage, source = request.stage, request.source
    compiler = cross.compiler()
    visibility = VISIBILITY[stage]
    types = raw.get("types", {})

    def members(key, visiting=None, depth=0):
        if depth > MAX_UBO_NESTING_DEPTH:
            raise ShaderError("reflection", f"UBO type nesting depth exceeds {MAX_UBO_NESTING_DEPTH}", source)
        visiting = set() if visiting is None else visiting
        if key in visiting:
            raise ShaderError("reflection", f"cyclic UBO type definition {key!r}", source)
        visiting.add(key)
        fields = types[key]["members"]
        result = []
        for field, size in zip(fields, cross.sizes(compiler, key, len(fields)), strict=True):
            typ = field["type"]
            nested = members(typ, visiting, depth + 1) if typ in types else []
            entry = dict(name=field["name"], type=types[typ]["name"] if nested else typ,
                         offset=field["offset"], size=size, array=field.get("array", []),
                         arrayStride=field.get("array_stride", 0), matrixStride=field.get("matrix_stride", 0),
                         rowMajor=field.get("row_major", False))
            if nested:
                entry["members"] = nested
                if len(nested) == 1 and nested[0]["name"] == "data" and nested[0]["array"] and not entry["array"]:
                    entry.update(array=nested[0]["array"], arrayStride=nested[0]["arrayStride"],
                                 elementType=nested[0]["type"])
            result.append(entry)
        visiting.remove(key)
        return result

    unknown = set(raw) - set(TYPES) - {"entryPoints", "inputs", "outputs", "types", "push_constants"}
    if unknown:
        raise ShaderError("reflection", f"unsupported resource categories {sorted(unknown)}", source)
    slots = {}
    for category, kind in TYPES.items():
        for value in raw.get(category, []):
            group, binding = value["set"], value["binding"]
            key = group, binding
            if not (0 <= group < 4 and 0 <= binding < 16):
                raise ShaderError("binding", f"set={group} binding={binding} exceeds Nova limits", source)
            if key in slots:
                raise ShaderError("collision", f"set={group} binding={binding} conflict between "
                                  f"{slots[key]['name']} and {value['name']}", source)
            dims = value.get("array", [1])
            if len(dims) != 1 or dims[0] < 1 or not all(value.get("array_size_is_literal", [])):
                raise ShaderError("binding", "unsupported descriptor array", source)
            if category == "ssbos" and value.get("readonly"):
                descriptor = "ReadOnlyStorageBuffer"
            elif category == "images" and value.get("readonly"):
                descriptor = "ReadOnlyStorageTexture"
            else:
                descriptor = kind
            entry = dict(binding=binding, name=value["name"], type=descriptor, count=dims[0], visibility=visibility)
            if category in ("ubos", "ssbos"):
                entry.update(blockSize=value["block_size"], members=members(value["type"]))
            else:
                entry["resourceType"] = value["type"]
            slots[key] = entry
    groups = []
    for group in range(4):
        entries = [slots[key] for key in sorted(slots) if key[0] == group]
        for index, item in enumerate(entries):
            item["flattenedSlot"] = index
        groups.append(dict(group=group, entries=entries))
    push = []
    for block in raw.get("push_constants", []):
        fields = members(block["type"])
        offset = min(field["offset"] for field in fields)
        end = max(field["offset"] + field["size"] for field in fields)
        push.append(dict(name=block["name"], visibility=visibility, offset=offset, size=end-offset, members=fields))
    if stage == "compute" and raw.get("inputs"):
        raise ShaderError("shader_stage", "compute stage must not declare vertex inputs", source)
    layout = attributes(raw.get("inputs", []) if stage == "vertex" else [], source)
    stage_interface = None
    if stage in ("vertex", "fragment"):
        stage_interface = {
            "inputs": [
                {"location": int(v["location"]), "type": str(v["type"])}
                for v in sorted(raw.get("inputs", []), key=lambda x: x.get("location", -1))
                if "location" in v
            ],
            "outputs": [
                {"location": int(v["location"]), "type": str(v["type"])}
                for v in sorted(raw.get("outputs", []), key=lambda x: x.get("location", -1))
                if "location" in v
            ],
        }
    entry_meta = raw["entryPoints"][0]
    workgroup_size = entry_meta.get("workgroup_size")
    if stage == "compute":
        spec_flags = entry_meta.get("workgroup_size_is_spec_constant_id") or []
        if any(spec_flags):
            raise ShaderError("shader_stage", "compute workgroupSize cannot use specialization constants", source)
        if (not isinstance(workgroup_size, (list, tuple)) or len(workgroup_size) != 3
                or any(type(v) is not int or v <= 0 or v > MAX_WORKGROUP_AXIS for v in workgroup_size)
                or workgroup_size[0] * workgroup_size[1] * workgroup_size[2] > MAX_WORKGROUP_INVOCATIONS):
            raise ShaderError("shader_stage", f"invalid compute workgroupSize {workgroup_size!r}", source)
        workgroup_size = [int(workgroup_size[0]), int(workgroup_size[1]), int(workgroup_size[2])]
    result = dict(schema=1, entry=request.spec["entry"], stage=stage, vertexLayout=layout, groups=groups,
                  pushConstants=push, layoutSha256=digest(canonical([groups, layout, push])),
                  workgroupSize=workgroup_size)
    if stage_interface is not None:
        result["stageInterface"] = stage_interface
    return result
