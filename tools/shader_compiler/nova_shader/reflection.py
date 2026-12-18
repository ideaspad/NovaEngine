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


def _flatten_v2_members(members_list, *, prefix="", base_offset=0, source="<reflection>", depth=0, budget=None):
    """Flatten nested UBO struct members and multi-dim arrays into SHADER_PACKAGE.md §3 tuples."""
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
                    ))
            else:
                flat.extend(_flatten_v2_members(
                    nested,
                    prefix=full_name,
                    base_offset=abs_offset,
                    source=source,
                    depth=depth + 1,
                    budget=budget,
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
            descriptor = "ReadOnlyStorageBuffer" if category == "ssbos" and value.get("readonly") else kind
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
    result = dict(schema=1, entry=request.spec["entry"], stage=stage, vertexLayout=layout, groups=groups,
                  pushConstants=push, layoutSha256=digest(canonical([groups, layout, push])),
                  workgroupSize=raw["entryPoints"][0].get("workgroup_size"))
    if stage_interface is not None:
        result["stageInterface"] = stage_interface
    return result
