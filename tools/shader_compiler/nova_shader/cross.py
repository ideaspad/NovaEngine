"""Private SPIRV-Cross C API access for exact sizes and combined sampler provenance."""
import ctypes as ct
import re

from .request import ShaderError, STAGES

# SPIRV-Cross C API controls and SPIR-V decorations from the pinned SDK.
DEPTH, FLIP, VERSION, ES = 0x1000003, 0x1000004, 0x2000008, 0x2000009
LOCATION, BINDING, SET = 30, 33, 34
UBO, INPUT, OUTPUT = 1, 3, 4
MAX_CROSS_ITEMS = 4096
U32_MAX = 0xFFFFFFFF


class Pair(ct.Structure):
    _fields_ = [(field, ct.c_uint32) for field in ("combined", "image", "sampler")]


class Resource(ct.Structure):
    _fields_ = [("id", ct.c_uint32), ("base", ct.c_uint32), ("type", ct.c_uint32), ("name", ct.c_char_p)]


class Cross:
    def __init__(self, dll, binary, request):
        if not isinstance(binary, (bytes, bytearray)) or len(binary) < 20 or (len(binary) % 4) != 0:
            raise ShaderError("cross", "invalid or unaligned SPIR-V binary", request.source)
        self.lib = ct.CDLL(str(dll))
        self.lib.spvc_context_create.argtypes = [ct.POINTER(ct.c_void_p)]
        self.lib.spvc_context_destroy.argtypes = [ct.c_void_p]
        self.lib.spvc_context_destroy.restype = None
        self.lib.spvc_context_get_last_error_string.argtypes = [ct.c_void_p]
        self.lib.spvc_context_get_last_error_string.restype = ct.c_char_p
        self.lib.spvc_context_parse_spirv.argtypes = [ct.c_void_p, ct.c_void_p, ct.c_size_t, ct.POINTER(ct.c_void_p)]
        self.lib.spvc_context_create_compiler.argtypes = [ct.c_void_p, ct.c_int, ct.c_void_p, ct.c_int, ct.POINTER(ct.c_void_p)]
        self.lib.spvc_compiler_create_compiler_options.argtypes = [ct.c_void_p, ct.POINTER(ct.c_void_p)]
        self.lib.spvc_compiler_options_set_uint.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_uint32]
        self.lib.spvc_compiler_options_set_bool.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_uint8]
        self.lib.spvc_compiler_install_compiler_options.argtypes = [ct.c_void_p, ct.c_void_p]
        self.lib.spvc_compiler_get_type_handle.argtypes = [ct.c_void_p, ct.c_uint32]
        self.lib.spvc_compiler_get_type_handle.restype = ct.c_void_p
        self.lib.spvc_compiler_get_declared_struct_member_size.argtypes = [ct.c_void_p, ct.c_void_p, ct.c_uint32, ct.POINTER(ct.c_size_t)]
        self.lib.spvc_compiler_create_shader_resources.argtypes = [ct.c_void_p, ct.POINTER(ct.c_void_p)]
        self.lib.spvc_resources_get_resource_list_for_type.argtypes = [ct.c_void_p, ct.c_int, ct.POINTER(ct.POINTER(Resource)), ct.POINTER(ct.c_size_t)]
        self.lib.spvc_compiler_build_combined_image_samplers.argtypes = [ct.c_void_p]
        self.lib.spvc_compiler_get_combined_image_samplers.argtypes = [ct.c_void_p, ct.POINTER(ct.POINTER(Pair)), ct.POINTER(ct.c_size_t)]
        self.lib.spvc_compiler_get_decoration.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_uint32]
        self.lib.spvc_compiler_get_decoration.restype = ct.c_uint32
        self.lib.spvc_compiler_set_name.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_char_p]
        self.lib.spvc_compiler_set_name.restype = None
        self.lib.spvc_compiler_compile.argtypes = [ct.c_void_p, ct.POINTER(ct.c_char_p)]
        self.ctx = ct.c_void_p()
        self.request = request
        self.words = (ct.c_uint32 * (len(binary) // 4)).from_buffer_copy(binary)

    def check(self, status):
        if status:
            reason = self.lib.spvc_context_get_last_error_string(self.ctx) if self.ctx else b"create context"
            if isinstance(reason, (bytes, bytearray)):
                message = reason.decode("utf-8", errors="replace") if reason else "unknown error"
            else:
                message = str(reason) if reason else "unknown error"
            raise ShaderError("cross", message, self.request.source)

    def __enter__(self):
        status = self.lib.spvc_context_create(ct.byref(self.ctx))
        if status:
            try:
                self.check(status)
            finally:
                if self.ctx:
                    self.lib.spvc_context_destroy(self.ctx)
                    self.ctx = ct.c_void_p()
        if not self.ctx:
            raise ShaderError("cross", "SPIRV-Cross returned null context", self.request.source)
        return self

    def __exit__(self, *_):
        if self.ctx:
            try:
                self.lib.spvc_context_destroy(self.ctx)
            finally:
                self.ctx = ct.c_void_p()

    def compiler(self):
        if not self.ctx:
            raise ShaderError("cross", "SPIRV-Cross context is not initialized", self.request.source)
        ir, compiler, options = ct.c_void_p(), ct.c_void_p(), ct.c_void_p()
        lib = self.lib
        self.check(lib.spvc_context_parse_spirv(self.ctx, self.words, ct.c_size_t(len(self.words)), ct.byref(ir)))
        if not ir:
            raise ShaderError("cross", "SPIRV-Cross returned null parsed IR", self.request.source)
        self.check(lib.spvc_context_create_compiler(self.ctx, 1, ir, 1, ct.byref(compiler)))
        if not compiler:
            raise ShaderError("cross", "SPIRV-Cross returned null compiler", self.request.source)
        self.check(lib.spvc_compiler_create_compiler_options(compiler, ct.byref(options)))
        if not options:
            raise ShaderError("cross", "SPIRV-Cross returned null compiler options", self.request.source)
        self.check(lib.spvc_compiler_options_set_uint(options, VERSION, 300))
        self.check(lib.spvc_compiler_options_set_bool(options, ES, 1))
        if self.request.stage == "vertex":
            self.check(lib.spvc_compiler_options_set_bool(options, DEPTH, 1))
            self.check(lib.spvc_compiler_options_set_bool(options, FLIP, int(self.request.spec["surface"] == "fbo")))
        self.check(lib.spvc_compiler_install_compiler_options(compiler, options))
        return compiler

    def sizes(self, compiler, type_key, length):
        if not isinstance(type_key, str):
            raise ShaderError("reflection", f"invalid block type key {type_key!r}", self.request.source)
        raw_id = type_key.removeprefix("_")
        if not raw_id or not raw_id.isascii() or not raw_id.isdigit():
            raise ShaderError("reflection", f"invalid block type key {type_key!r}", self.request.source)
        type_id = int(raw_id)
        if type_id > U32_MAX:
            raise ShaderError("reflection", f"block type id out of range {type_key!r}", self.request.source)
        if type(length) is not int or length < 0 or length > MAX_CROSS_ITEMS:
            raise ShaderError("reflection", f"invalid struct member count {length!r} for {type_key!r}", self.request.source)
        handle = ct.c_void_p(self.lib.spvc_compiler_get_type_handle(compiler, type_id))
        if not handle:
            raise ShaderError("reflection", f"unknown block {type_key}", self.request.source)
        for index in range(length):
            size = ct.c_size_t()
            self.check(self.lib.spvc_compiler_get_declared_struct_member_size(compiler, handle, index, ct.byref(size)))
            yield size.value

    def resources(self, resources, kind):
        values, count = ct.POINTER(Resource)(), ct.c_size_t()
        self.check(self.lib.spvc_resources_get_resource_list_for_type(resources, kind, ct.byref(values), ct.byref(count)))
        n = count.value
        if n == 0:
            return []
        if n > MAX_CROSS_ITEMS:
            raise ShaderError("cross", f"SPIRV-Cross resource count {n} exceeds limit {MAX_CROSS_ITEMS}", self.request.source)
        if not values:
            raise ShaderError("cross", f"SPIRV-Cross returned null resource list with count {n}", self.request.source)
        return [
            Resource(item.id, item.base, item.type, item.name if item.name is not None else b"")
            for item in values[:n]
        ]

    def _read_combined_pairs(self, compiler):
        lib = self.lib
        self.check(lib.spvc_compiler_build_combined_image_samplers(compiler))
        pairs, count = ct.POINTER(Pair)(), ct.c_size_t()
        self.check(lib.spvc_compiler_get_combined_image_samplers(compiler, ct.byref(pairs), ct.byref(count)))
        n = count.value
        if n == 0:
            return []
        if n > MAX_CROSS_ITEMS:
            raise ShaderError("cross", f"SPIRV-Cross combined sampler count {n} exceeds limit {MAX_CROSS_ITEMS}", self.request.source)
        if not pairs:
            raise ShaderError("cross", f"SPIRV-Cross returned null combined sampler list with count {n}", self.request.source)
        return pairs[:n]

    def combined_pairs(self, compiler):
        """Extract deterministic (image, sampler) logical slot pairs without requiring ESSL emission."""
        lib = self.lib
        raw_pairs = self._read_combined_pairs(compiler)

        def slot(resource):
            return tuple(lib.spvc_compiler_get_decoration(compiler, resource, key) for key in (SET, BINDING))

        seen = set()
        result = []
        for image, sampler in sorted((slot(p.image), slot(p.sampler)) for p in raw_pairs):
            key = (image, sampler)
            if key in seen:
                continue
            seen.add(key)
            result.append(dict(image=list(image), sampler=list(sampler)))
        return result

    def emit(self, compiler, rename):
        lib = self.lib
        resources = ct.c_void_p()
        self.check(lib.spvc_compiler_create_shader_resources(compiler, ct.byref(resources)))
        if not resources:
            raise ShaderError("cross", "SPIRV-Cross returned null shader resources", self.request.source)
        raw_pairs = self._read_combined_pairs(compiler)

        def slot(resource):
            return tuple(lib.spvc_compiler_get_decoration(compiler, resource, key) for key in (SET, BINDING))

        pair_list = sorted((slot(p.image), slot(p.sampler), p.combined) for p in raw_pairs)
        combined = []
        for unit, (image, sampler, identifier) in enumerate(pair_list):
            name = "novaTex_%d_%d_%d_%d" % (*image, *sampler)
            if rename:
                lib.spvc_compiler_set_name(compiler, identifier, name.encode())
            combined.append(dict(image=list(image), sampler=list(sampler), uniform=name, textureUnit=unit))
        blocks = []
        for resource in sorted(self.resources(resources, UBO), key=lambda v: slot(v.id)):
            group, binding = slot(resource.id)
            name = f"NovaBlock_{group}_{binding}"
            if rename:
                lib.spvc_compiler_set_name(compiler, resource.base, name.encode())
                lib.spvc_compiler_set_name(compiler, resource.id, f"novaUbo_{group}_{binding}".encode())
            blocks.append(dict(group=group, binding=binding, block=name, uniformBlock=len(blocks)))
        if rename:
            for kind in (INPUT, OUTPUT):
                for resource in self.resources(resources, kind):
                    loc = lib.spvc_compiler_get_decoration(compiler, resource.id, LOCATION)
                    varying = (kind == INPUT) == (self.request.stage == "fragment")
                    prefix = "novaV" if varying else ("novaA" if kind == INPUT else "novaOut")
                    lib.spvc_compiler_set_name(compiler, resource.id, f"{prefix}{loc}".encode())
        data = ct.c_char_p()
        self.check(lib.spvc_compiler_compile(compiler, ct.byref(data)))
        if not data.value:
            raise ShaderError("cross", "SPIRV-Cross returned empty GLSL output", self.request.source)
        try:
            text = data.value.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ShaderError("cross", "SPIRV-Cross returned non-UTF-8 GLSL output", self.request.source) from exc
        return text.replace("\r\n", "\n"), dict(uniformBlocks=blocks, combinedSamplers=combined)


def export_es(tools, cross, manifest, folder):
    request = cross.request
    stage = request.stage
    bindings = {(g["group"], e["binding"]): e for g in manifest["groups"] for e in g["entries"]}
    if stage == "compute" or any("Storage" in e["type"] for e in bindings.values()):
        raise ShaderError("webgl2", "compute and storage resources require a different target", request.source)
    if manifest["pushConstants"] or any(e["count"] != 1 for e in bindings.values()):
        raise ShaderError("webgl2", "push constants and descriptor arrays require explicit lowering", request.source)
    flags = ["--es", "--version", "300"]
    if stage == "vertex":
        flags.append("--fixup-clipspace")
        if request.spec["surface"] == "fbo":
            flags.append("--flip-vert-y")
    try:
        cli = tools.run("spirv-cross", ["module.spv", *flags], folder, request.source)
    except ShaderError as exc:
        raise ShaderError("webgl2", str(exc), request.source) from exc
    original, original_map = cross.emit(cross.compiler(), False)
    # CLI assigns friendly names to synthetic uniforms while the C API uses
    # numeric IDs. Compare the *whole* token stream modulo this bijection.
    sampler_decl = r"\buniform\s+(?:\w+\s+)?[iu]?sampler\w*\s+(\w+);"
    left, right = re.findall(sampler_decl, original), re.findall(sampler_decl, cli)
    if len(left) != len(right) or len(set(left)) != len(left) or len(set(right)) != len(right):
        raise ShaderError("webgl2", "non-bijective combined sampler names", request.source)
    names = dict(zip(left, right))
    original = re.sub(r"\b\w+\b", lambda m: names.get(m[0], m[0]), original)
    if original.split() != cli.split():
        raise ShaderError("webgl2", "SPIRV-Cross CLI/library translation mismatch", request.source)
    source, remap = cross.emit(cross.compiler(), True)
    if remap != original_map or not source.startswith("#version 300 es\n"):
        raise ShaderError("webgl2", "unstable remap or wrong GLSL profile", request.source)
    # ESSL 300 has no layout(binding=...). The link-time API consumes this explicit map.
    if re.search(r"\blayout\s*\([^)]*\bbinding\b[^)]*\)", source, re.S) or re.search(r"^\s*#\s*extension\b", source, re.M):
        raise ShaderError("webgl2", "unapproved extension or binding qualifier", request.source)
    source = re.sub(r"^precision \w+ (?:float|int);\n", "", source, flags=re.M)
    source = source.replace("#version 300 es\n", "#version 300 es\nprecision highp float;\nprecision highp int;\n", 1)
    seen = set()
    for block in remap["uniformBlocks"]:
        key = block["group"], block["binding"]
        if bindings.get(key, {}).get("type") != "UniformBuffer" or not re.search(
                rf"\buniform\s+{block['block']}\s*\{{", source):
            raise ShaderError("webgl2", f"uniform block mismatch {key}", request.source)
        seen.add(key)
    for pair in remap["combinedSamplers"]:
        for field, descriptor in (("image", "SampledTexture"), ("sampler", "Sampler")):
            key = tuple(pair[field])
            if bindings.get(key, {}).get("type") != descriptor:
                raise ShaderError("webgl2", f"sampler mapping mismatch {key}", request.source)
            seen.add(key)
        if not re.search(rf"\buniform\s+(?:\w+\s+)?[iu]?sampler\w*\s+{pair['uniform']};", source):
            raise ShaderError("webgl2", "combined sampler declaration missing", request.source)
    if seen != set(bindings) or len(remap["combinedSamplers"]) > 16:
        raise ShaderError("webgl2", "unmapped descriptors or texture unit overflow", request.source)
    remap.update(fixupClipspace=stage == "vertex", flipVertY="--flip-vert-y" in flags)
    manifest["backendBindingRemap"] = remap
    name = f"web.{STAGES[stage]}"
    (folder / name).write_bytes(source.encode())
    tools.run("glslangValidator", ["-S", STAGES[stage], name], folder, request.source)
    return source.encode()
