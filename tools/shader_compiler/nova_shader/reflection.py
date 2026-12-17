"""Map SPIR-V reflection to Nova's four BindGroupLayoutDesc groups."""
from .request import ShaderError, canonical, digest

TYPES = {"ubos": "UniformBuffer", "ssbos": "StorageBuffer", "separate_images": "SampledTexture",
         "separate_samplers": "Sampler", "images": "StorageTexture"}
VISIBILITY = {"vertex": 1, "fragment": 2, "compute": 4}
FORMATS = {"float": ("Float32", 4), "vec2": ("Float32x2", 8), "vec3": ("Float32x3", 12),
           "vec4": ("Float32x4", 16), "uint": ("Uint32", 4)}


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

    def members(key):
        fields = types[key]["members"]
        result = []
        for field, size in zip(fields, cross.sizes(compiler, key, len(fields)), strict=True):
            typ = field["type"]
            nested = members(typ) if typ in types else []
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
    return dict(schema=1, entry=request.spec["entry"], stage=stage, vertexLayout=layout, groups=groups,
                pushConstants=push, layoutSha256=digest(canonical([groups, layout, push])),
                workgroupSize=raw["entryPoints"][0].get("workgroup_size"))
