"""Verify SPIR-V against the host ABI. Obtain image/sampler pairs from SPIRV-Cross C API."""
import ctypes as ct
import re

from fixtures import LAYOUT, STRIDE


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_fields(actual, expected):
    for name, value in expected.items():
        require(actual.get(name) == value, f"{name}: expected {value}, got {actual.get(name)}")


def resources(*modules):
    slots = {}
    for module in modules:
        for kind in ("ubos", "separate_images", "separate_samplers"):
            for item in module.get(kind, []):
                key = (item["set"], item["binding"])
                if key in slots:
                    raise ValueError(f"set={key[0]} binding={key[1]} conflict: "
                                     f"{slots[key][1]} and {item['name']}")
                slots[key] = (kind, item["name"])
    return slots


def interface(stage, key):
    return sorted((v["location"], v["type"]) for v in stage[key])


def verify(vert, frag, slang):
    name = "Frame_std140" if slang else "Frame"
    slots = resources(vert, frag)
    require(slots == {(0, 0): ("ubos", name), (0, 1): ("separate_images", "atlas"),
                      (0, 2): ("separate_samplers", "pointFilter"),
                      (0, 3): ("separate_samplers", "linearFilter")}, f"binding drift {slots}")
    require(interface(vert, "inputs") == [(i, f"vec{n}") for i, (_, n) in enumerate(LAYOUT)],
            "vertex attribute locations/types")
    require(interface(vert, "outputs") == interface(frag, "inputs") == [(0, "vec3"), (1, "vec4")],
            "stage interface")
    require(interface(frag, "outputs") == [(0, "vec4")], "fragment output")
    block, = vert["ubos"]
    members = vert["types"][block["type"]]["members"]
    matrix, tint = members[0], members[-1]
    # Slang wraps the std140 array in a one-member struct.
    array = tint
    if tint["type"] in vert["types"]:
        array, = vert["types"][tint["type"]]["members"]
        require(array["offset"] == 0, "tint.data.offset")
    fields = {"M.name": matrix["name"], "M.type": matrix["type"], "M.offset": matrix["offset"],
              "M.stride": matrix["matrix_stride"], "M.rowMajor": matrix.get("row_major", False),
              "tint.name": tint["name"], "tint.offset": tint["offset"], "tint.type": array["type"],
              "tint.length": array["array"], "tint.stride": array["array_stride"],
              "tint[1].offset": tint["offset"] + array["array_stride"], "bytes": block["block_size"]}
    check_fields(fields, {"M.name": "M", "M.type": "mat4", "M.offset": 0, "M.stride": 16,
                          "M.rowMajor": slang, "tint.name": "tint", "tint.offset": 64,
                          "tint.type": "vec4", "tint.length": [2], "tint.stride": 16,
                          "tint[1].offset": 80, "bytes": 96})
    require(len(members) == 2, "extra UBO members")
    return dict(vertexStride=STRIDE, attributes=LAYOUT, block=name, point=0, fields=fields,
                slots=[(s, b, *slots[s, b]) for s, b in sorted(slots)])


class Pair(ct.Structure):
    _fields_ = [(n, ct.c_uint) for n in ("combined", "image", "sampler")]


def remap(dll, binary, cli, save):
    """Compare library output to CLI modulo sampler names. Never infer pairing by concatenation."""
    lib = ct.CDLL(str(dll))
    ctx, ir, compiler, options = (ct.c_void_p() for _ in range(4))
    lib.spvc_context_get_last_error_string.restype = ct.c_char_p

    def check(result):
        if result:
            raise ValueError(lib.spvc_context_get_last_error_string(ctx) if ctx else "spvc_context_create")

    check(lib.spvc_context_create(ct.byref(ctx)))
    try:
        words = (ct.c_uint * (len(binary)//4)).from_buffer_copy(binary)
        check(lib.spvc_context_parse_spirv(ctx, words, ct.c_size_t(len(words)), ct.byref(ir)))
        check(lib.spvc_context_create_compiler(ctx, 1, ir, 1, ct.byref(compiler)))  # GLSL, take ownership
        check(lib.spvc_compiler_create_compiler_options(compiler, ct.byref(options)))
        check(lib.spvc_compiler_options_set_uint(options, 0x2000008, 300))
        check(lib.spvc_compiler_options_set_bool(options, 0x2000009, 1))
        check(lib.spvc_compiler_install_compiler_options(compiler, options))
        check(lib.spvc_compiler_build_combined_image_samplers(compiler))
        pairs, count = ct.POINTER(Pair)(), ct.c_size_t()
        check(lib.spvc_compiler_get_combined_image_samplers(compiler, ct.byref(pairs), ct.byref(count)))
        require(count.value == 2, "expected two combined samplers")
        records = []
        for i in range(count.value):
            p = pairs[i]
            # SpvDecorationDescriptorSet = 34, SpvDecorationBinding = 33.
            def slot(resource):
                return [lib.spvc_compiler_get_decoration(compiler, resource, d) for d in (34, 33)]
            label = f"pairId{p.combined}"
            lib.spvc_compiler_set_name(compiler, p.combined, label.encode())
            records.append(dict(ids=[p.image, p.sampler, p.combined], image=slot(p.image),
                                sampler=slot(p.sampler), label=label))
        source = ct.c_char_p()
        check(lib.spvc_compiler_compile(compiler, ct.byref(source)))
        library = source.value.decode().replace("\r\n", "\n")
        save.write_text(library, encoding="utf-8")
        names = r"uniform highp sampler2D (\w+);"
        lhs, rhs = re.findall(names, library), re.findall(names, cli)
        require(len(lhs) == len(rhs) == 2 and len(set(rhs)) == 2, "combined declarations")
        for item in records:
            item["uniform"] = rhs[lhs.index(item["label"])]
            item["unit"] = item["sampler"][1] - 2
            library = library.replace(item["label"], item["uniform"])
        require(library.split() == cli.split(), "CLI/library fragment mismatch")
        records.sort(key=lambda item: item["unit"])
        require([(r["image"], r["sampler"]) for r in records] == [([0, 1], [0, 2]), ([0, 1], [0, 3])],
                "combined slots")
        return records
    finally:
        lib.spvc_context_destroy(ctx)
