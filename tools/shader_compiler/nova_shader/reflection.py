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
MAX_DESCRIPTOR_SETS = 4
MAX_BINDINGS_PER_SET = 16
MAX_VERTEX_LOCATIONS = 16
MAX_DESCRIPTOR_ARRAY_COUNT = 16
U32_MAX = 0xFFFFFFFF


def _require_dict(value, label, code, source):
    if not isinstance(value, dict):
        raise ShaderError(code, f"{label} must be a JSON object", source)
    return value


def _require_list(value, label, code, source, *, allow_tuple=False):
    allowed = (list, tuple) if allow_tuple else list
    if not isinstance(value, allowed):
        raise ShaderError(code, f"{label} must be a list", source)
    return value


def _require_str(value, label, code, source, *, non_empty=True):
    if not isinstance(value, str) or (non_empty and not value):
        raise ShaderError(code, f"{label} must be a {'non-empty ' if non_empty else ''}string", source)
    return value


def _require_int(value, label, code, source, *, lo=0, hi=U32_MAX):
    if type(value) is not int or value < lo or value > hi:
        raise ShaderError(code, f"{label} {value!r} must be an integer in {lo}..{hi}", source)
    return value


def _require_bool(value, label, code, source):
    if type(value) is not bool:
        raise ShaderError(code, f"{label} {value!r} must be a boolean", source)
    return value


def _require_u32_add(a, b, label, code, source):
    total = a + b
    if total < 0 or total > U32_MAX:
        raise ShaderError(code, f"{label} overflows 32-bit unsigned range ({a} + {b})", source)
    return total


def _parse_essl_block_names(remap, source):
    if remap is None:
        return {}
    _require_dict(remap, "backendBindingRemap", "shader_stage", source)
    raw_blocks = remap.get("uniformBlocks", [])
    _require_list(raw_blocks, "backendBindingRemap.uniformBlocks", "shader_stage", source, allow_tuple=True)
    result = {}
    for idx, item in enumerate(raw_blocks):
        _require_dict(item, f"backendBindingRemap.uniformBlocks[{idx}]", "shader_stage", source)
        g = _require_int(item.get("group"), f"uniformBlocks[{idx}].group", "shader_stage", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
        b = _require_int(item.get("binding"), f"uniformBlocks[{idx}].binding", "shader_stage", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
        name = _require_str(item.get("block"), f"uniformBlocks[{idx}].block", "shader_stage", source)
        key = (g, b)
        if key in result and result[key] != name:
            raise ShaderError("shader_stage", f"conflicting ESSL uniformBlock remap at {key}", source)
        result[key] = name
    return result


def _parse_combined_pairs(raw_pairs, *, is_essl, res_by_slot, source):
    _require_list(raw_pairs, "combinedSamplerPairs", "shader_stage", source, allow_tuple=True)
    pairs_by_key = {}
    for idx, p in enumerate(raw_pairs):
        _require_dict(p, f"pairs[{idx}]", "shader_stage", source)
        img = _require_list(p.get("image"), f"pairs[{idx}].image", "shader_stage", source, allow_tuple=True)
        smp = _require_list(p.get("sampler"), f"pairs[{idx}].sampler", "shader_stage", source, allow_tuple=True)
        if len(img) != 2 or len(smp) != 2:
            raise ShaderError("shader_stage", f"pairs[{idx}] image/sampler must be [group, binding]", source)
        ig = _require_int(img[0], f"pairs[{idx}].image[0]", "shader_stage", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
        ib = _require_int(img[1], f"pairs[{idx}].image[1]", "shader_stage", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
        sg = _require_int(smp[0], f"pairs[{idx}].sampler[0]", "shader_stage", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
        sb = _require_int(smp[1], f"pairs[{idx}].sampler[1]", "shader_stage", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
        if res_by_slot.get((ig, ib)) != "texture":
            raise ShaderError("shader_stage", f"pair image slot ({ig},{ib}) does not resolve to texture", source)
        if res_by_slot.get((sg, sb)) != "sampler":
            raise ShaderError("shader_stage", f"pair sampler slot ({sg},{sb}) does not resolve to sampler", source)
        name = _require_str(p.get("uniform"), f"pairs[{idx}].uniform", "shader_stage", source) if is_essl else ""
        key = (ig, ib, sg, sb)
        if key in pairs_by_key:
            if pairs_by_key[key] != name:
                raise ShaderError("shader_stage", f"conflicting combined sampler definition at {key}", source)
            continue
        pairs_by_key[key] = name
    return [[ig, ib, sg, sb, name, False] for (ig, ib, sg, sb), name in sorted(pairs_by_key.items())]


def _parse_v2_vertex_inputs(legacy_reflection, source):
    vlayout = _require_dict(legacy_reflection.get("vertexLayout"), "vertexLayout", "shader_stage", source)
    attrs = _require_list(vlayout.get("attributes"), "vertexLayout.attributes", "shader_stage", source, allow_tuple=True)
    parsed = []
    seen_locs = set()
    for idx, attr in enumerate(attrs):
        _require_dict(attr, f"vertexLayout.attributes[{idx}]", "shader_stage", source)
        loc = _require_int(attr.get("location"), f"vertexLayout.attributes[{idx}].location", "shader_stage", source, lo=0, hi=MAX_VERTEX_LOCATIONS - 1)
        if loc in seen_locs:
            raise ShaderError("shader_stage", f"duplicate vertex input location {loc}", source)
        seen_locs.add(loc)
        t = attr.get("type")
        if not isinstance(t, str) or t not in V2_INPUT_TYPES:
            raise ShaderError("shader_stage", f"unsupported vertex input type {t!r}", source)
        scalar, comps = V2_INPUT_TYPES[t]
        parsed.append([loc, scalar, comps])
    parsed.sort(key=lambda item: item[0])
    return parsed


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
    _require_list(members_list, "members", "shader_stage", source, allow_tuple=True)
    if budget is None:
        budget = [0]
    flat = []
    for idx, member in enumerate(members_list):
        _require_dict(member, f"members[{idx}]", "shader_stage", source)
        raw_name = _require_str(member.get("name"), f"members[{idx}].name", "shader_stage", source)
        full_name = f"{prefix}.{raw_name}" if prefix else raw_name
        rel_offset = _require_int(member.get("offset"), f"{full_name}.offset", "shader_stage", source, lo=0, hi=U32_MAX)
        abs_offset = _require_u32_add(base_offset, rel_offset, f"{full_name}.offset", "shader_stage", source)
        nested = member.get("members")
        if nested is not None:
            _require_list(nested, f"{full_name}.members", "shader_stage", source, allow_tuple=True)
        element_type = member.get("elementType")
        if element_type is not None:
            _require_str(element_type, f"{full_name}.elementType", "shader_stage", source)
        raw_arr = member.get("array", [])
        arr = _require_list(raw_arr, f"{full_name}.array", "shader_stage", source, allow_tuple=True)
        if nested and not element_type:
            if arr:
                if allow_runtime_array and len(arr) == 1 and type(arr[0]) is int and arr[0] == 0:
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
                    dim_val = _require_int(dim, f"{full_name}.array dim", "shader_stage", source, lo=1, hi=MAX_UBO_STRUCT_ARRAY_COUNT)
                    count *= dim_val
                    if count > MAX_UBO_STRUCT_ARRAY_COUNT:
                        raise ShaderError("shader_stage", f"UBO struct array count exceeds {MAX_UBO_STRUCT_ARRAY_COUNT} in {full_name}", source)
                stride = _require_int(member.get("arrayStride", 0), f"{full_name}.arrayStride", "shader_stage", source, lo=0, hi=U32_MAX)
                if count > 1 and stride <= 0:
                    raise ShaderError("shader_stage", f"missing arrayStride for struct array {full_name}", source)
                if count > 1:
                    _require_u32_add(abs_offset, (count - 1) * stride, f"{full_name} struct array offset", "shader_stage", source)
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

        typ_name = element_type if element_type is not None else member.get("type")
        if not isinstance(typ_name, str) or typ_name not in _SCALAR_VEC_MAT_MAP:
            raise ShaderError("shader_stage", f"unsupported UBO member type {typ_name!r} for {full_name}", source)
        scalar, rows, cols = _SCALAR_VEC_MAT_MAP[typ_name]
        is_matrix = cols > 1
        raw_mat_stride = _require_int(member.get("matrixStride", 0), f"{full_name}.matrixStride", "shader_stage", source, lo=0, hi=U32_MAX)
        raw_row_major = _require_bool(member.get("rowMajor", False), f"{full_name}.rowMajor", "shader_stage", source)
        matrix_stride = raw_mat_stride if is_matrix else 0
        row_major = raw_row_major if is_matrix else False
        if is_matrix:
            major_dim = rows if row_major else cols
            minor_dim = cols if row_major else rows
            if matrix_stride < 4 * minor_dim:
                raise ShaderError("shader_stage", f"matrixStride {matrix_stride} too small for {full_name}", source)
            elem_min = matrix_stride * major_dim
            if elem_min > U32_MAX:
                raise ShaderError("shader_stage", f"matrix element size overflow in {full_name}", source)
        else:
            elem_min = 4 * rows * cols
        member_size = _require_int(member.get("size"), f"{full_name}.size", "shader_stage", source, lo=0, hi=U32_MAX)
        if arr:
            if allow_runtime_array and len(arr) == 1 and type(arr[0]) is int and arr[0] == 0:
                # SPIR-V OpTypeRuntimeArray (RWStructuredBuffer<T>/StructuredBuffer<T>):
                # represent one canonical element slot with its reflected stride/size.
                count = 1
                array_stride = 0
                raw_stride = _require_int(member.get("arrayStride", 0), f"{full_name}.arrayStride", "shader_stage", source, lo=0, hi=U32_MAX)
                member_size = max(member_size, raw_stride, elem_min)
                min_total = elem_min
            else:
                count = 1
                for dim in arr:
                    dim_val = _require_int(dim, f"{full_name}.array dim", "shader_stage", source, lo=1, hi=U32_MAX)
                    count *= dim_val
                    if count > U32_MAX:
                        raise ShaderError("shader_stage", f"array element count overflow in {full_name}", source)
                if count == 1:
                    array_stride = 0
                    min_total = elem_min
                elif len(arr) == 1:
                    array_stride = _require_int(member.get("arrayStride", 0), f"{full_name}.arrayStride", "shader_stage", source, lo=0, hi=U32_MAX)
                    if array_stride < elem_min:
                        raise ShaderError("shader_stage", f"arrayStride {array_stride} too small for {full_name}", source)
                    min_total = array_stride * count
                else:
                    if member_size <= 0 or member_size % count != 0:
                        raise ShaderError("shader_stage", f"non-uniform multi-dimensional array stride in {full_name}", source)
                    flattened_stride = member_size // count
                    if flattened_stride < elem_min:
                        raise ShaderError("shader_stage", f"flattened multi-dimensional array stride too small in {full_name}", source)
                    array_stride = flattened_stride
                    min_total = array_stride * count
        else:
            count = 1
            array_stride = 0
            min_total = elem_min
        if min_total > U32_MAX:
            raise ShaderError("shader_stage", f"array byte size overflow in {full_name}", source)
        if member_size <= 0 or member_size < min_total:
            raise ShaderError("shader_stage", f"member size {member_size} < minimum {min_total} in {full_name}", source)
        _require_u32_add(abs_offset, member_size, f"{full_name} range", "shader_stage", source)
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
    flat.sort(key=lambda item: (item[4], item[0]))
    if depth == 0:
        seen_names = set()
        prev_end = 0
        for item in flat:
            name, off, sz = item[0], item[4], item[5]
            if name in seen_names:
                raise ShaderError("shader_stage", f"duplicate flattened UBO member name {name!r}", source)
            seen_names.add(name)
            if off < prev_end:
                raise ShaderError("shader_stage", f"overlapping UBO member {name!r} at offset {off} < {prev_end}", source)
            prev_end = off + sz
    return flat


def reflect_to_v2(legacy_reflection, *, target, backend_type):
    """Convert compiler reflection output to SHADER_PACKAGE.md §3 reflection object."""
    _require_dict(legacy_reflection, "legacy_reflection", "shader_stage", "<reflection>")
    req_obj = legacy_reflection.get("request")
    source = req_obj.get("source", "<reflection>") if isinstance(req_obj, dict) and isinstance(req_obj.get("source"), str) else "<reflection>"
    stage = legacy_reflection.get("stage")
    if stage not in ("vertex", "fragment"):
        raise ShaderError("shader_stage", f"SHADER_PACKAGE v2 supports vertex/fragment stages, got {stage!r}", source)
    if legacy_reflection.get("pushConstants"):
        raise ShaderError("shader_stage", "2D baseline v2 rejects push constants", source)

    inputs = _parse_v2_vertex_inputs(legacy_reflection, source) if stage == "vertex" else []

    is_essl = (target, backend_type) in (("web", "WebGL2"), ("android", "GLES3"))
    remap = legacy_reflection.get("backendBindingRemap")
    essl_block_names = _parse_essl_block_names(remap, source) if is_essl else {}

    resources = []
    blocks = []
    seen_slots = {}
    kind_map = {"UniformBuffer": "buffer", "SampledTexture": "texture", "Sampler": "sampler"}
    raw_groups = _require_list(legacy_reflection.get("groups"), "groups", "shader_stage", source, allow_tuple=True)
    for g_pos, grp in enumerate(raw_groups):
        _require_dict(grp, f"groups[{g_pos}]", "shader_stage", source)
        g_idx = _require_int(grp.get("group"), f"groups[{g_pos}].group", "shader_stage", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
        entries = _require_list(grp.get("entries"), f"groups[{g_pos}].entries", "shader_stage", source, allow_tuple=True)
        for e_pos, entry in enumerate(entries):
            _require_dict(entry, f"groups[{g_pos}].entries[{e_pos}]", "shader_stage", source)
            b_idx = _require_int(entry.get("binding"), f"groups[{g_pos}].entries[{e_pos}].binding", "shader_stage", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
            slot_key = (g_idx, b_idx)
            if slot_key in seen_slots:
                raise ShaderError("shader_stage", f"duplicate resource slot ({g_idx},{b_idx})", source)
            count = entry.get("count", 1)
            if type(count) is not int or count != 1:
                raise ShaderError("shader_stage", f"unexpanded resource array at ({g_idx},{b_idx})", source)
            entry_type = entry.get("type")
            kind = kind_map.get(entry_type) if isinstance(entry_type, str) else None
            if kind is None:
                raise ShaderError("shader_stage", f"unsupported 2D resource kind {entry_type!r}", source)
            seen_slots[slot_key] = kind
            if kind == "buffer":
                flat_members = _flatten_v2_members(entry.get("members", []), source=source)
                byte_size = _require_int(entry.get("blockSize"), f"buffer({g_idx},{b_idx}).blockSize", "shader_stage", source, lo=1, hi=U32_MAX)
                for m in flat_members:
                    if m[4] + m[5] > byte_size:
                        raise ShaderError("shader_stage", f"UBO member {m[0]!r} exceeds blockSize {byte_size}", source)
                resources.append([g_idx, b_idx, "buffer", byte_size, flat_members])
                if is_essl:
                    if slot_key not in essl_block_names:
                        raise ShaderError("shader_stage", f"missing ESSL uniformBlock remap for ({g_idx},{b_idx})", source)
                    block_name = essl_block_names[slot_key]
                else:
                    block_name = _require_str(entry.get("name"), f"buffer({g_idx},{b_idx}).name", "shader_stage", source)
                blocks.append([g_idx, b_idx, block_name, False])
            else:
                resources.append([g_idx, b_idx, kind, 0, []])

    resources.sort(key=lambda r: (r[0], r[1]))
    blocks.sort(key=lambda b: (b[0], b[1]))

    remap_dict = _require_dict(remap, "backendBindingRemap", "shader_stage", source) if remap is not None else {}
    raw_pairs = (
        remap_dict.get("combinedSamplers", [])
        if is_essl
        else (legacy_reflection.get("combinedSamplerPairs") if legacy_reflection.get("combinedSamplerPairs") is not None else remap_dict.get("combinedSamplers", []))
    )
    pairs = _parse_combined_pairs(raw_pairs, is_essl=is_essl, res_by_slot=seen_slots, source=source)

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


def _collect_stage_slots(reflection, label, source):
    groups = _require_list(reflection.get("groups"), f"{label}.groups", "shader_program", source, allow_tuple=True)
    slots = {}
    for g_pos, grp in enumerate(groups):
        _require_dict(grp, f"{label}.groups[{g_pos}]", "shader_program", source)
        g_idx = _require_int(grp.get("group"), f"{label}.groups[{g_pos}].group", "shader_program", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
        entries = _require_list(grp.get("entries"), f"{label}.groups[{g_pos}].entries", "shader_program", source, allow_tuple=True)
        for e_pos, entry in enumerate(entries):
            _require_dict(entry, f"{label}.groups[{g_pos}].entries[{e_pos}]", "shader_program", source)
            b_idx = _require_int(entry.get("binding"), f"{label}.groups[{g_pos}].entries[{e_pos}].binding", "shader_program", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
            slot = (g_idx, b_idx)
            if slot in slots:
                raise ShaderError("shader_program", f"duplicate resource slot {slot} in {label}", source)
            slots[slot] = {k: v for k, v in entry.items() if k not in ("visibility", "name", "flattenedSlot")}
    return slots


def validate_stage_varying_interface(vs_reflection, fs_reflection):
    """Validate offline VS->FS varying locations/types and cross-stage binding slot compatibility."""
    _require_dict(vs_reflection, "vs_reflection", "shader_program", "<reflection>")
    _require_dict(fs_reflection, "fs_reflection", "shader_program", "<reflection>")
    if "groups" in vs_reflection and "groups" in fs_reflection:
        vs_slots = _collect_stage_slots(vs_reflection, "vs_reflection", "<reflection>")
        fs_slots = _collect_stage_slots(fs_reflection, "fs_reflection", "<reflection>")
        for slot in sorted(set(vs_slots) & set(fs_slots)):
            if vs_slots[slot] != fs_slots[slot]:
                raise ShaderError(
                    "shader_program",
                    f"cross-stage binding slot collision at set={slot[0]} binding={slot[1]}",
                )
    vs_if = vs_reflection.get("stageInterface")
    fs_if = fs_reflection.get("stageInterface")
    if vs_if is None or fs_if is None:
        return
    _require_dict(vs_if, "vs_reflection.stageInterface", "shader_program", "<reflection>")
    _require_dict(fs_if, "fs_reflection.stageInterface", "shader_program", "<reflection>")
    vs_raw_outs = _require_list(vs_if.get("outputs", []), "vs.stageInterface.outputs", "shader_program", "<reflection>", allow_tuple=True)
    fs_raw_ins = _require_list(fs_if.get("inputs", []), "fs.stageInterface.inputs", "shader_program", "<reflection>", allow_tuple=True)
    vs_outs = {}
    for idx, item in enumerate(vs_raw_outs):
        _require_dict(item, f"vs.stageInterface.outputs[{idx}]", "shader_program", "<reflection>")
        if "location" not in item:
            continue
        loc = _require_int(item["location"], f"vs.stageInterface.outputs[{idx}].location", "shader_program", "<reflection>", lo=0, hi=MAX_VERTEX_LOCATIONS - 1)
        typ = _require_str(item.get("type"), f"vs.stageInterface.outputs[{idx}].type", "shader_program", "<reflection>")
        if loc in vs_outs:
            raise ShaderError("shader_program", f"duplicate VS varying output location={loc}")
        vs_outs[loc] = typ
    seen_fs_locs = set()
    for idx, item in enumerate(fs_raw_ins):
        _require_dict(item, f"fs.stageInterface.inputs[{idx}]", "shader_program", "<reflection>")
        if "location" not in item:
            continue
        loc = _require_int(item["location"], f"fs.stageInterface.inputs[{idx}].location", "shader_program", "<reflection>", lo=0, hi=MAX_VERTEX_LOCATIONS - 1)
        typ = _require_str(item.get("type"), f"fs.stageInterface.inputs[{idx}].type", "shader_program", "<reflection>")
        if loc in seen_fs_locs:
            raise ShaderError("shader_program", f"duplicate FS varying input location={loc}")
        seen_fs_locs.add(loc)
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

    _require_list(vs_inputs, "vs_inputs", "shader_stage", source, allow_tuple=True)
    expected_by_loc = {}
    for inp in vs_inputs:
        if not isinstance(inp, (list, tuple)) or len(inp) != 3:
            raise ShaderError("shader_stage", f"invalid VS reflection input {inp!r}", source)
        loc, scalar, comps = inp
        loc_val = _require_int(loc, "VS input location", "shader_stage", source, lo=0, hi=MAX_VERTEX_LOCATIONS - 1)
        if loc_val in expected_by_loc:
            raise ShaderError("shader_stage", f"duplicate VS reflection input location {loc_val}", source)
        if scalar not in ("f32", "u32"):
            raise ShaderError("shader_stage", f"unsupported VS input scalar {scalar!r}", source)
        comps_val = _require_int(comps, "VS input components", "shader_stage", source, lo=1, hi=4)
        expected_by_loc[loc_val] = (scalar, comps_val)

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
    if type(c_stride) is not int or type(g_stride) is not int or c_stride <= 0 or c_stride > U32_MAX or c_stride != g_stride:
        raise ShaderError(
            "shader_program",
            f"compute/graphics shared layout elementStride mismatch: compute={c_stride!r}, graphics={g_stride!r}",
            source,
        )

    c_min = compute_binding.get("minByteSize", 0)
    g_min = graphics_binding.get("minByteSize", 0)
    if type(c_min) is not int or type(g_min) is not int or c_min <= 0 or g_min <= 0 or c_min > U32_MAX or g_min > c_min:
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
        if (any(type(v) is not int or v < 0 or v > U32_MAX for v in (c_off, c_len, g_off, g_len))
                or c_off + c_len > U32_MAX or g_off + g_len > U32_MAX
                or g_off < c_off or (g_off + g_len) > (c_off + c_len) or g_len == 0):
            raise ShaderError(
                "shader_program",
                f"graphics visibleRange {list(g_vis)} exceeds compute written range {list(c_vis)}",
                source,
            )

    c_members = compute_binding.get("members") or []
    g_members = graphics_binding.get("members") or []
    _require_list(c_members, "compute_binding.members", "shader_program", source, allow_tuple=True)
    _require_list(g_members, "graphics_binding.members", "shader_program", source, allow_tuple=True)
    if not c_members or not g_members:
        raise ShaderError("shader_program", "compute/graphics shared layout requires explicit member lists", source)
    if len(c_members) != len(g_members):
        raise ShaderError(
            "shader_program",
            f"compute/graphics shared layout member count mismatch: compute={len(c_members)}, graphics={len(g_members)}",
            source,
        )
    for idx, (cm, gm) in enumerate(zip(c_members, g_members)):
        if not isinstance(cm, (list, tuple)) or not isinstance(gm, (list, tuple)):
            raise ShaderError("shader_program", f"shared layout member[{idx}] must be a sequence", source)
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
    _require_dict(legacy_reflection, "legacy_reflection", "shader_stage", "<reflection>")
    req_obj = legacy_reflection.get("request")
    source = req_obj.get("source", "<reflection>") if isinstance(req_obj, dict) and isinstance(req_obj.get("source"), str) else "<reflection>"
    stage = legacy_reflection.get("stage")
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
        inputs = _parse_v2_vertex_inputs(legacy_reflection, source)
    elif stage == "compute":
        vlayout = legacy_reflection.get("vertexLayout")
        if vlayout is not None:
            _require_dict(vlayout, "vertexLayout", "shader_stage", source)
            if vlayout.get("attributes"):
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
        raw_caps = legacy_reflection.get("requiredCapabilities")
        if raw_caps is None:
            raw_caps = ["Compute"]
        if not isinstance(raw_caps, (list, tuple)):
            raise ShaderError("shader_schema", "requiredCapabilities must be a list of strings", source)
        cap_set = set()
        for idx, cap in enumerate(raw_caps):
            cap_set.add(_require_str(cap, f"requiredCapabilities[{idx}]", "shader_schema", source))
        required_capabilities = sorted(cap_set)

    remap = legacy_reflection.get("backendBindingRemap")
    essl_block_names = _parse_essl_block_names(remap, source) if is_essl else {}

    resources = []
    blocks = []
    bindings = []
    slot_counters = {}
    seen_slots = {}
    explicit_phys_slots = set()
    has_storage_buffer = False
    has_storage_texture = False
    raw_groups = _require_list(legacy_reflection.get("groups"), "groups", "shader_stage", source, allow_tuple=True)
    for g_pos, grp in enumerate(raw_groups):
        _require_dict(grp, f"groups[{g_pos}]", "shader_stage", source)
        g_idx = _require_int(grp.get("group"), f"groups[{g_pos}].group", "shader_stage", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
        entries = _require_list(grp.get("entries"), f"groups[{g_pos}].entries", "shader_stage", source, allow_tuple=True)
        for e_pos, entry in enumerate(entries):
            _require_dict(entry, f"groups[{g_pos}].entries[{e_pos}]", "shader_stage", source)
            b_idx = _require_int(entry.get("binding"), f"groups[{g_pos}].entries[{e_pos}].binding", "shader_stage", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
            slot_key = (g_idx, b_idx)
            if slot_key in seen_slots:
                raise ShaderError("shader_stage", f"duplicate resource slot ({g_idx},{b_idx})", source)
            count = entry.get("count", 1)
            if type(count) is not int or count != 1:
                raise ShaderError("shader_stage", f"unexpanded resource array at ({g_idx},{b_idx})", source)
            entry_type = entry.get("type")
            kind = _LEGACY_TO_UNIFIED_KIND.get(entry_type) if isinstance(entry_type, str) else None
            if kind is None:
                raise ShaderError("shader_stage", f"unsupported unified resource kind {entry_type!r}", source)
            seen_slots[slot_key] = kind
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
                phys_slot = _require_int(phys_slot, f"resource({g_idx},{b_idx}).physicalSlot", "shader_stage", source, lo=0, hi=U32_MAX)
                explicit_phys_slots.add(slot_key)
            if kind == "buffer":
                flat_members = _flatten_v2_members(entry.get("members", []), source=source)
                byte_size = _require_int(entry.get("blockSize"), f"buffer({g_idx},{b_idx}).blockSize", "shader_stage", source, lo=1, hi=U32_MAX)
                for m in flat_members:
                    if m[4] + m[5] > byte_size:
                        raise ShaderError("shader_stage", f"UBO member {m[0]!r} exceeds blockSize {byte_size}", source)
                alignment = _require_int(entry.get("alignment", 16), f"buffer({g_idx},{b_idx}).alignment", "shader_stage", source, lo=1, hi=U32_MAX)
                if (alignment & (alignment - 1)) != 0:
                    raise ShaderError("shader_stage", f"uniform buffer ({g_idx},{b_idx}) alignment must be power-of-2", source)
                resources.append([g_idx, b_idx, "buffer", byte_size, flat_members])
                if is_essl:
                    if slot_key not in essl_block_names:
                        raise ShaderError("shader_stage", f"missing ESSL uniformBlock remap for ({g_idx},{b_idx})", source)
                    block_name = essl_block_names[slot_key]
                else:
                    block_name = _require_str(entry.get("name"), f"buffer({g_idx},{b_idx}).name", "shader_stage", source)
                blocks.append([g_idx, b_idx, block_name, False])
                bindings.append({
                    "group": g_idx,
                    "binding": b_idx,
                    "kind": kind,
                    "access": access,
                    "stages": stage_bit,
                    "alignment": alignment,
                    "minByteSize": byte_size,
                    "elementStride": byte_size,
                    "physicalSlot": phys_slot,
                    "members": flat_members,
                })
            elif kind in ("storage_buffer_ro", "storage_buffer_rw"):
                flat_members = _flatten_v2_members(
                    entry.get("members", []), source=source, allow_runtime_array=True,
                )
                inferred_end = max((m[4] + m[5] for m in flat_members), default=0)
                raw_block_size = _require_int(entry.get("blockSize", 0), f"storage_buffer({g_idx},{b_idx}).blockSize", "shader_stage", source, lo=0, hi=U32_MAX)
                byte_size = max(raw_block_size, inferred_end)
                if byte_size <= 0 or byte_size > U32_MAX:
                    raise ShaderError("shader_stage", f"storage buffer ({g_idx},{b_idx}) requires blockSize in 1..{U32_MAX}", source)
                raw_elem_stride = _require_int(entry.get("elementStride", 0), f"storage_buffer({g_idx},{b_idx}).elementStride", "shader_stage", source, lo=0, hi=U32_MAX)
                elem_stride = raw_elem_stride or byte_size
                if elem_stride <= 0 or elem_stride > U32_MAX:
                    raise ShaderError("shader_stage", f"storage buffer ({g_idx},{b_idx}) requires elementStride > 0", source)
                alignment = _require_int(entry.get("alignment", 16), f"storage_buffer({g_idx},{b_idx}).alignment", "shader_stage", source, lo=1, hi=U32_MAX)
                if (alignment & (alignment - 1)) != 0:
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
                    "physicalSlot": phys_slot,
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
                    "physicalSlot": phys_slot,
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

    remap_dict = _require_dict(remap, "backendBindingRemap", "shader_stage", source) if remap is not None else {}
    raw_pairs = (
        remap_dict.get("combinedSamplers", [])
        if is_essl
        else (legacy_reflection.get("combinedSamplerPairs") if legacy_reflection.get("combinedSamplerPairs") is not None else remap_dict.get("combinedSamplers", []))
    )
    pairs = _parse_combined_pairs(raw_pairs, is_essl=is_essl, res_by_slot=seen_slots, source=source)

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
    _require_dict(vs_refl, "vs_refl", "shader_program", "<reflection>")
    _require_dict(fs_refl, "fs_refl", "shader_program", "<reflection>")
    vs_layout = _require_dict(vs_refl.get("layout"), "vs_refl.layout", "shader_program", "<reflection>")
    fs_layout = _require_dict(fs_refl.get("layout"), "fs_refl.layout", "shader_program", "<reflection>")
    vs_res = _require_list(vs_layout.get("resources"), "vs_refl.layout.resources", "shader_program", "<reflection>", allow_tuple=True)
    fs_res = _require_list(fs_layout.get("resources"), "fs_refl.layout.resources", "shader_program", "<reflection>", allow_tuple=True)
    vs_inputs = _require_list(vs_layout.get("inputs"), "vs_refl.layout.inputs", "shader_program", "<reflection>", allow_tuple=True)
    vs_pairs = _require_list(vs_refl.get("pairs", []), "vs_refl.pairs", "shader_program", "<reflection>", allow_tuple=True)
    fs_pairs = _require_list(fs_refl.get("pairs", []), "fs_refl.pairs", "shader_program", "<reflection>", allow_tuple=True)
    vs_blocks = _require_list(vs_refl.get("blocks", []), "vs_refl.blocks", "shader_program", "<reflection>", allow_tuple=True)
    fs_blocks = _require_list(fs_refl.get("blocks", []), "fs_refl.blocks", "shader_program", "<reflection>", allow_tuple=True)

    vs_by_slot = {}
    for idx, r in enumerate(vs_res):
        if not isinstance(r, (list, tuple)) or len(r) < 3:
            raise ShaderError("shader_program", f"invalid VS resource at index {idx}")
        slot = (_require_int(r[0], "vs resource group", "shader_program", "<reflection>", lo=0, hi=MAX_DESCRIPTOR_SETS - 1),
                _require_int(r[1], "vs resource binding", "shader_program", "<reflection>", lo=0, hi=MAX_BINDINGS_PER_SET - 1))
        if slot in vs_by_slot:
            raise ShaderError("shader_program", f"duplicate VS resource slot {slot}")
        vs_by_slot[slot] = list(r)
    fs_by_slot = {}
    for idx, r in enumerate(fs_res):
        if not isinstance(r, (list, tuple)) or len(r) < 3:
            raise ShaderError("shader_program", f"invalid FS resource at index {idx}")
        slot = (_require_int(r[0], "fs resource group", "shader_program", "<reflection>", lo=0, hi=MAX_DESCRIPTOR_SETS - 1),
                _require_int(r[1], "fs resource binding", "shader_program", "<reflection>", lo=0, hi=MAX_BINDINGS_PER_SET - 1))
        if slot in fs_by_slot:
            raise ShaderError("shader_program", f"duplicate FS resource slot {slot}")
        fs_by_slot[slot] = list(r)
        if slot in vs_by_slot and vs_by_slot[slot] != fs_by_slot[slot]:
            raise ShaderError("shader_program", f"cross-stage resource collision at slot {slot}")

    combined_pairs = {(p[0], p[1], p[2], p[3]) for p in vs_pairs} | {(p[0], p[1], p[2], p[3]) for p in fs_pairs}
    vs_ubos = {(b[0], b[1]) for b in vs_blocks}
    fs_ubos = {(b[0], b[1]) for b in fs_blocks}
    vs_storage = sum(1 for r in vs_res if r[2] in UNIFIED_STORAGE_KINDS)
    fs_storage = sum(1 for r in fs_res if r[2] in UNIFIED_STORAGE_KINDS)
    int_inputs = sum(1 for inp in vs_inputs if isinstance(inp, (list, tuple)) and len(inp) >= 2 and inp[1] == "u32")
    return {
        "vsTextureUnits": len(vs_pairs),
        "fsTextureUnits": len(fs_pairs),
        "totalTextureUnits": len(combined_pairs),
        "vsUniformBlocks": len(vs_ubos),
        "fsUniformBlocks": len(fs_ubos),
        "totalUniformBlocks": len(vs_ubos | fs_ubos),
        "vsStorageResources": vs_storage,
        "fsStorageResources": fs_storage,
        "vertexInputCount": len(vs_inputs),
        "integerVertexInputCount": int_inputs,
        "staticCurveReadsUpperBound": _require_int(static_curve_reads, "static_curve_reads", "shader_program", "<reflection>", lo=0, hi=U32_MAX),
    }


def attributes(inputs, source):
    # SPIR-V only specifies location and type. Nova's default single-stream layout
    # is tightly packed in location order. Offsets are not guessed from source order.
    _require_list(inputs, "vertex inputs", "vertex", source, allow_tuple=True)
    validated = []
    for idx, value in enumerate(inputs):
        _require_dict(value, f"vertex input[{idx}]", "vertex", source)
        loc = value.get("location")
        typ = value.get("type")
        if (type(loc) is not int or not (0 <= loc < MAX_VERTEX_LOCATIONS)
                or not isinstance(typ, str) or typ not in FORMATS or "array" in value):
            raise ShaderError("vertex", f"unsupported or duplicate vertex input {value}", source)
        validated.append((loc, typ, value))
    rows = []
    stride = 0
    for loc, typ, value in sorted(validated, key=lambda item: item[0]):
        if rows and rows[-1]["location"] == loc:
            raise ShaderError("vertex", f"unsupported or duplicate vertex input {value}", source)
        fmt, size = FORMATS[typ]
        rows.append(dict(location=loc, bufferSlot=0, type=typ, format=fmt, offset=stride, byteSize=size))
        stride += size
    return dict(attributes=rows, buffers=[dict(slot=0, stride=stride, perInstance=False)] if rows else [])


def _has_runtime_array(field):
    arr = field.get("array", [])
    if arr == [0]:
        return True
    return any(_has_runtime_array(sub) for sub in field.get("members", []))


def reflect(request, raw, cross):
    stage, source = request.stage, request.source
    if stage not in VISIBILITY:
        raise ShaderError("shader_stage", f"unsupported shader stage {stage!r}", source)
    _require_dict(raw, "spirv-cross reflection", "reflection", source)
    unknown = set(raw) - set(TYPES) - {"entryPoints", "inputs", "outputs", "types", "push_constants"}
    if unknown:
        raise ShaderError("reflection", f"unsupported resource categories {sorted(unknown)}", source)
    types = _require_dict(raw.get("types", {}), "types", "reflection", source)
    entry_points = _require_list(raw.get("entryPoints"), "entryPoints", "reflection", source)
    if not entry_points:
        raise ShaderError("reflection", "missing entryPoints in reflection JSON", source)
    entry_meta = _require_dict(entry_points[0], "entryPoints[0]", "reflection", source)

    compiler = cross.compiler()
    visibility = VISIBILITY[stage]

    def members(key, visiting=None, depth=0):
        if depth > MAX_UBO_NESTING_DEPTH:
            raise ShaderError("reflection", f"UBO type nesting depth exceeds {MAX_UBO_NESTING_DEPTH}", source)
        _require_str(key, "type key", "reflection", source)
        if key not in types:
            raise ShaderError("reflection", f"unknown reflected type {key!r}", source)
        visiting = set() if visiting is None else visiting
        if key in visiting:
            raise ShaderError("reflection", f"cyclic UBO type definition {key!r}", source)
        visiting.add(key)
        type_def = _require_dict(types[key], f"types[{key!r}]", "reflection", source)
        fields = _require_list(type_def.get("members"), f"types[{key!r}].members", "reflection", source)
        try:
            sizes_list = list(cross.sizes(compiler, key, len(fields)))
        except ShaderError:
            raise
        except (TypeError, ValueError, AttributeError) as exc:
            raise ShaderError("reflection", f"failed to query member sizes for {key!r}: {exc}", source) from exc
        if len(sizes_list) != len(fields):
            raise ShaderError("reflection", f"member size count mismatch for {key!r}", source)
        result = []
        for idx, (field, size) in enumerate(zip(fields, sizes_list)):
            _require_dict(field, f"types[{key!r}].members[{idx}]", "reflection", source)
            fname = _require_str(field.get("name"), f"types[{key!r}].members[{idx}].name", "reflection", source)
            typ = _require_str(field.get("type"), f"types[{key!r}].members[{idx}].type", "reflection", source)
            offset = _require_int(field.get("offset"), f"{fname}.offset", "reflection", source, lo=0, hi=U32_MAX)
            size_val = _require_int(size, f"{fname}.size", "reflection", source, lo=0, hi=U32_MAX)
            _require_u32_add(offset, size_val, f"{fname} byte range", "reflection", source)
            raw_arr = _require_list(field.get("array", []), f"{fname}.array", "reflection", source)
            arr = [_require_int(d, f"{fname}.array dim", "reflection", source, lo=0, hi=U32_MAX) for d in raw_arr]
            arr_stride = _require_int(field.get("array_stride", 0), f"{fname}.array_stride", "reflection", source, lo=0, hi=U32_MAX)
            mat_stride = _require_int(field.get("matrix_stride", 0), f"{fname}.matrix_stride", "reflection", source, lo=0, hi=U32_MAX)
            row_major = _require_bool(field.get("row_major", False), f"{fname}.row_major", "reflection", source)
            nested = members(typ, visiting, depth + 1) if typ in types else []
            if nested:
                nested_name = _require_str(types[typ].get("name"), f"types[{typ!r}].name", "reflection", source)
                out_type = nested_name
            else:
                out_type = typ
            entry = dict(name=fname, type=out_type, offset=offset, size=size_val, array=arr,
                         arrayStride=arr_stride, matrixStride=mat_stride, rowMajor=row_major)
            if nested:
                entry["members"] = nested
                if len(nested) == 1 and nested[0]["name"] == "data" and nested[0]["array"] and not entry["array"]:
                    entry.update(array=nested[0]["array"], arrayStride=nested[0]["arrayStride"],
                                 elementType=nested[0]["type"])
            result.append(entry)
        visiting.remove(key)
        return result

    slots = {}
    for category, kind in TYPES.items():
        cat_items = _require_list(raw.get(category, []), category, "reflection", source)
        for idx, value in enumerate(cat_items):
            _require_dict(value, f"{category}[{idx}]", "reflection", source)
            group = _require_int(value.get("set"), f"{category}[{idx}].set", "binding", source, lo=0, hi=MAX_DESCRIPTOR_SETS - 1)
            binding = _require_int(value.get("binding"), f"{category}[{idx}].binding", "binding", source, lo=0, hi=MAX_BINDINGS_PER_SET - 1)
            rname = _require_str(value.get("name"), f"{category}[{idx}].name", "reflection", source)
            rtype = _require_str(value.get("type"), f"{category}[{idx}].type", "reflection", source)
            key = group, binding
            if key in slots:
                raise ShaderError("collision", f"set={group} binding={binding} conflict between "
                                  f"{slots[key]['name']} and {rname}", source)
            if "array" in value:
                dims = _require_list(value["array"], f"{rname}.array", "binding", source)
                if len(dims) != 1 or type(dims[0]) is not int or not (1 <= dims[0] <= MAX_DESCRIPTOR_ARRAY_COUNT):
                    raise ShaderError("binding", "unsupported descriptor array", source)
                lit_flags = value.get("array_size_is_literal")
                if (not isinstance(lit_flags, list) or len(lit_flags) != len(dims)
                        or any(type(f) is not bool or not f for f in lit_flags)):
                    raise ShaderError("binding", "unsupported descriptor array", source)
                count = dims[0]
            else:
                if "array_size_is_literal" in value:
                    lit_flags = value["array_size_is_literal"]
                    if not isinstance(lit_flags, list) or any(type(f) is not bool or not f for f in lit_flags):
                        raise ShaderError("binding", "unsupported descriptor array", source)
                count = 1
            readonly = _require_bool(value.get("readonly", False), f"{rname}.readonly", "reflection", source)
            if category == "ssbos" and readonly:
                descriptor = "ReadOnlyStorageBuffer"
            elif category == "images" and readonly:
                descriptor = "ReadOnlyStorageTexture"
            else:
                descriptor = kind
            entry = dict(binding=binding, name=rname, type=descriptor, count=count, visibility=visibility)
            if category in ("ubos", "ssbos"):
                lo_block = 1 if category == "ubos" else 0
                block_size = _require_int(value.get("block_size"), f"{rname}.block_size", "reflection", source, lo=lo_block, hi=U32_MAX)
                fields = members(rtype)
                for field in fields:
                    end = _require_u32_add(field["offset"], field["size"], f"{rname}.{field['name']} range", "reflection", source)
                    if block_size > 0 and (category == "ubos" or not _has_runtime_array(field)) and end > block_size:
                        raise ShaderError(
                            "reflection",
                            f"member {field['name']!r} end {end} exceeds block_size {block_size} in {rname!r}",
                            source,
                        )
                entry.update(blockSize=block_size, members=fields)
            else:
                entry["resourceType"] = rtype
            slots[key] = entry
    groups = []
    for group in range(MAX_DESCRIPTOR_SETS):
        entries = [slots[key] for key in sorted(slots) if key[0] == group]
        for index, item in enumerate(entries):
            item["flattenedSlot"] = index
        groups.append(dict(group=group, entries=entries))
    push = []
    raw_push = _require_list(raw.get("push_constants", []), "push_constants", "reflection", source)
    for idx, block in enumerate(raw_push):
        _require_dict(block, f"push_constants[{idx}]", "reflection", source)
        pname = _require_str(block.get("name"), f"push_constants[{idx}].name", "reflection", source)
        ptype = _require_str(block.get("type"), f"push_constants[{idx}].type", "reflection", source)
        fields = members(ptype)
        if not fields:
            raise ShaderError("reflection", f"push_constants block {pname!r} has no members", source)
        offset = min(field["offset"] for field in fields)
        end = max(_require_u32_add(field["offset"], field["size"], f"{pname}.{field['name']} range", "reflection", source) for field in fields)
        push.append(dict(name=pname, visibility=visibility, offset=offset, size=end - offset, members=fields))
    push.sort(key=lambda item: (item["offset"], item["name"]))
    raw_inputs = _require_list(raw.get("inputs", []), "inputs", "reflection", source)
    raw_outputs = _require_list(raw.get("outputs", []), "outputs", "reflection", source)
    if stage == "compute" and raw_inputs:
        raise ShaderError("shader_stage", "compute stage must not declare vertex inputs", source)
    layout = attributes(raw_inputs if stage == "vertex" else [], source)
    stage_interface = None
    if stage in ("vertex", "fragment"):
        def _extract_io(items, label):
            parsed = []
            seen_locs = set()
            for idx, item in enumerate(items):
                _require_dict(item, f"{label}[{idx}]", "reflection", source)
                if "location" not in item:
                    continue
                loc = _require_int(item["location"], f"{label}[{idx}].location", "reflection", source, lo=0, hi=MAX_VERTEX_LOCATIONS - 1)
                if loc in seen_locs:
                    raise ShaderError("reflection", f"duplicate {label} location {loc}", source)
                seen_locs.add(loc)
                typ = _require_str(item.get("type"), f"{label}[{idx}].type", "reflection", source)
                parsed.append({"location": loc, "type": typ})
            parsed.sort(key=lambda x: x["location"])
            return parsed

        stage_interface = {
            "inputs": _extract_io(raw_inputs, "inputs"),
            "outputs": _extract_io(raw_outputs, "outputs"),
        }
    workgroup_size = entry_meta.get("workgroup_size")
    if stage == "compute":
        spec_flags = entry_meta.get("workgroup_size_is_spec_constant_id")
        if spec_flags is not None:
            _require_list(spec_flags, "workgroup_size_is_spec_constant_id", "shader_stage", source, allow_tuple=True)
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
