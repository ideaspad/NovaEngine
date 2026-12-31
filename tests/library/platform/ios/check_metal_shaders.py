"""Static MSL 2.4 / Apple3 Metal shader, backend, and release IPA layout verifier.

HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED:
  Pure-Python 3.11+ offline static verifier for NovaEngine SPEC-010 (LIB) iOS
  Metal graphics (ADR-0031: iOS 15.0+, Apple3, MSL 2.4; ADR-0012: zero STL).

  Audits:
    1. engine/rendering/library/src/quad_metal.metal:
       - Pure ASCII, zero embedded NULs, valid MSL 2.4 header & namespace.
       - Vertex attribute slots 0..3 & types matching 48-byte Vertex ABI and
         pipeline.cpp (Float32x2, Float32x2, Float32x4, Float32x4 on buffer 0).
       - Varyings ([[position]], [[flat]] bounds), top-left NDC parity (no Y-flip).
       - Fragment binding parity (texture(0) only, zero sampler/buffer slots)
         matching pipeline.cpp MetalBindingRemap / PipelineMetalBinding.
       - Rejects forbidden MSL 3.x / Apple4+ / raytracing / mesh / tile /
         imageblock / OpenGL / Vulkan / HLSL constructs on iOS 15 + Apple3 floor.
    2. engine/rendering/library/src/metal.mm:
       - Pure ASCII, zero STL (ADR-0012), iPhoneOS non-simulator guard.
       - All 8 LIB backend hooks + PollShutdown wiring + main-thread +
         @autoreleasepool hygiene.
       - MTLPixelFormatBGRA8Unorm + framebufferOnly=YES + logical RGBA8Unorm
         framebuffer-only swapchain and synchronous offscreen capture.
       - Rejects OpenGL ES, GLKit, MoltenVK, Vulkan, runtime MSL source
         compilation, and unconditional Apple4+ / Metal 3+ / iOS 16+ APIs.
    3. Build & release .ipa / .app layout:
       - Verifies CMakeLists.txt compiles quad_metal.metal offline via
         -std=ios-metal2.4 into embedded metallib header and never installs raw
         .metal/.air files; verifies NovaIos.csproj, platform_ios.py, and
         verify_ipa.py enforce no raw .metal/.air bundling.
       - Optional --ipa <path> inspects a release .ipa archive or .app directory
         and rejects any raw .metal/.air/.hlsl/.glsl/.slang shader sources,
         forbidden GLES/MoltenVK libraries, or invalid (non-MTLB) .metallib files.

  Does NOT compile shaders with Apple Xcode 27 and does NOT claim macOS or
  physical iPhoneOS arm64 execution.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import zipfile

HERE = Path(__file__).resolve().parent
DEFAULT_REPO_ROOT = HERE.parents[3]

REL_SHADER = "engine/rendering/library/src/quad_metal.metal"
REL_BACKEND = "engine/rendering/library/src/metal.mm"
REL_PIPELINE = "engine/rendering/library/src/pipeline.cpp"
REL_CMAKE = "engine/rendering/library/CMakeLists.txt"
REL_CSPROJ = "engine/modules/managed/ios/NovaIos.csproj"
REL_BUILDER = "tools/project_builder/nova_builder/platform_ios.py"
REL_VERIFY_IPA = "tests/library/platform/ios/verify_ipa.py"

EXPECTED_VERTEX_ATTRIBUTES: dict[int, tuple[str, str]] = {
    0: ("float2", "Float32x2"),
    1: ("float2", "Float32x2"),
    2: ("float4", "Float32x4"),
    3: ("float4", "Float32x4"),
}

# Forbidden MSL 3.x / Apple4+ / non-Metal tokens in quad_metal.metal on iOS 15 + Apple3 + MSL 2.4.
FORBIDDEN_MSL_PATTERNS: tuple[tuple[str, re.Pattern[str], str], ...] = (
    ("MSL3_MESH_OBJECT_STAGE", re.compile(r"\b(?:mesh|object)\s+[A-Za-z_][A-Za-z0-9_<>]*\s+[A-Za-z_]\w*\s*\("),
     "MSL 3.0 mesh/object shader stages require iOS 16+ / Apple7+ and are forbidden on MSL 2.4 / Apple3"),
    ("MSL3_MESH_ATTR", re.compile(r"\[\[\s*(?:mesh|object|payload)\s*\]\]"),
     "MSL 3.0 mesh/object attributes are forbidden on MSL 2.4 / Apple3"),
    ("MSL3_METAL_MESH_TYPE", re.compile(r"\bmetal::mesh\s*<"),
     "metal::mesh<...> requires MSL 3.0+ and is forbidden on MSL 2.4"),
    ("MSL3_RAYTRACING", re.compile(r"\b(?:metal::raytracing|ray_data|intersector\s*<|"
                                   r"primitive_acceleration_structure|instance_acceleration_structure|"
                                   r"intersection_result)\b"),
     "Metal raytracing requires Apple6+/iOS 14-16+ enhancements and is forbidden in LIB quad baseline"),
    ("MSL3_BFLOAT", re.compile(r"\b(?:bfloat[234]?|metal_bfloat)\b"),
     "bfloat types require MSL 3.1+ / Apple9+ and are forbidden on MSL 2.4 / Apple3"),
    ("MSL3_TENSOR", re.compile(r"\b(?:metal_tensor|tensor\s*<)\b"),
     "Metal tensor types require MSL 4.0 and are forbidden on MSL 2.4 / Apple3"),
    ("APPLE4_RASTER_ORDER_GROUP", re.compile(r"\[\[\s*raster_order_group\s*\("),
     "raster_order_group requires Apple4+ and is forbidden on Apple3 baseline"),
    ("APPLE4_IMAGEBLOCK_TILE", re.compile(r"\b(?:imageblock|tile_shader)\b|\[\[\s*(?:imageblock_data|tile)\s*\]\]"),
     "Imageblocks / tile shaders require Apple4+ and are forbidden on Apple3 baseline"),
    ("APPLE4_SIMDGROUP", re.compile(r"\b(?:simdgroup_matrix|simd_shuffle|simd_broadcast|simd_sum|quad_shuffle)\b|"
                                    r"\[\[\s*simdgroup_"),
     "SIMD-group / quad-group intrinsics require Apple4+/Apple6+ and are forbidden on Apple3 baseline"),
    ("APPLE7_BARYCENTRIC", re.compile(r"\[\[\s*(?:barycentric_coord|primitive_id)\s*\]\]"),
     "Barycentric / primitive_id attributes require Apple7+ and are forbidden on Apple3 baseline"),
    ("NON_METAL_SHADER_SYNTAX", re.compile(r"\b(?:gl_Position|texelFetch|SV_Position|SV_Target)\b|^\s*#version\b",
                                           re.MULTILINE),
     "Non-Metal GLSL/HLSL syntax detected in quad_metal.metal"),
    ("NDC_Y_FLIP", re.compile(r"-\s*in\.clipXY\.y"),
     "quad_metal.metal must not negate clipXY.y (vertices.cpp already emits Metal top-left NDC)"),
)

# Forbidden APIs / backends in metal.mm on iOS 15.0 + Apple3 baseline (ADR-0031).
FORBIDDEN_BACKEND_PATTERNS: tuple[tuple[str, re.Pattern[str], str], ...] = (
    ("FORBIDDEN_OPENGLES", re.compile(r"<\s*(?:OpenGLES|GLKit)/|\b(?:EAGLContext|CAEAGLLayer|GLKView|"
                                      r"glDrawArrays|glCreateShader)\b"),
     "OpenGL ES / GLKit calls are strictly forbidden on iOS (ADR-0031: Metal single backend)"),
    ("FORBIDDEN_MOLTENVK", re.compile(r"\b(?:MoltenVK|libMoltenVK|vkCreateInstance|vkCreateDevice|"
                                      r"VK_MVK_ios_surface|VK_EXT_metal_surface)\b"),
     "MoltenVK / Vulkan calls are strictly forbidden on iOS (ADR-0031: Metal single backend)"),
    ("FORBIDDEN_RUNTIME_MSL_COMPILE", re.compile(r"\bnewLibraryWithSource\s*:|\bMTLCompileOptions\b|"
                                                 r"\bMTLLanguageVersion3_[0-9]\b"),
     "Runtime MSL compilation / MSL 3.x language selection is forbidden in metal.mm (use offline MSL 2.4 metallib)"),
    ("FORBIDDEN_APPLE4_PLUS_FAMILY", re.compile(r"\bMTLGPUFamily(?:Apple[4-9]|Metal[3-9]|Mac[0-9]|Common[0-9])\b"),
     "metal.mm must not require Apple4+ / Metal3+ GPU families (ADR-0031 baseline floor is Apple3)"),
    ("FORBIDDEN_METAL3_IOS16_API", re.compile(r"\b(?:MTLMeshRenderPipelineDescriptor|MTLAccelerationStructure|"
                                              r"MTL4CommandBuffer|MTL4CommandQueue|MTLIOCommandQueue|"
                                              r"MTLResidencySet|MTLBinaryArchive|"
                                              r"newIOCommandQueueWithDescriptor|newAccelerationStructureWithDescriptor|"
                                              r"newMeshRenderPipelineStateWithDescriptor)\b"),
     "Metal 3 / Metal 4 / iOS 16+ APIs are forbidden on the iOS 15.0 baseline in metal.mm"),
    ("FORBIDDEN_FRAMEBUFFER_ONLY_NO", re.compile(r"\bframebufferOnly\s*=\s*(?:NO|false|0)\b"),
     "CAMetalLayer.framebufferOnly must remain YES on iOS (do not disable display compression/tile memory)"),
    ("FORBIDDEN_LAYER_NON_BGRA8", re.compile(r"\bpixelFormat\s*=\s*MTLPixelFormat(?!BGRA8Unorm\b)[A-Za-z0-9_]+"),
     "CAMetalLayer.pixelFormat must be MTLPixelFormatBGRA8Unorm"),
)

FORBIDDEN_STL_HEADERS = frozenset({
    "algorithm", "any", "array", "bitset", "chrono", "codecvt", "complex",
    "deque", "exception", "expected", "filesystem", "flat_map", "flat_set",
    "format", "forward_list", "fstream", "functional", "future", "iomanip",
    "ios", "iosfwd", "iostream", "istream", "iterator", "list", "locale",
    "map", "mdspan", "memory", "multimap", "multiset", "numeric", "optional",
    "ostream", "print", "queue", "random", "ranges", "regex", "set",
    "shared_mutex", "span", "sstream", "stack", "stdexcept", "streambuf",
    "string", "string_view", "strstream", "system_error", "thread", "tuple",
    "typeinfo", "unordered_map", "unordered_set", "valarray", "variant",
    "vector",
})

ALLOWED_STD_PRIMITIVES = frozenset({
    "nothrow", "nothrow_t", "move", "forward", "swap", "exchange", "declval",
    "initializer_list", "numeric_limits", "atomic", "atomic_flag",
    "memory_order", "memory_order_relaxed", "memory_order_consume",
    "memory_order_acquire", "memory_order_release", "memory_order_acq_rel",
    "memory_order_seq_cst", "mutex", "recursive_mutex", "unique_lock",
    "lock_guard", "condition_variable", "size_t", "ptrdiff_t", "nullptr_t",
    "max_align_t", "byte", "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "intptr_t", "uintptr_t",
    "integral_constant", "true_type", "false_type", "void_t",
})

ALLOWED_STD_PREFIXES = (
    "is_", "enable_if", "conditional", "remove_", "add_", "decay",
    "underlying_type", "make_signed", "make_unsigned",
)

FORBIDDEN_IPA_SHADER_SUFFIXES = (".metal", ".air", ".hlsl", ".glsl", ".vert", ".frag", ".slang")
FORBIDDEN_IPA_BACKEND_TOKENS = ("opengles", "glkit", "moltenvk", "libmoltenvk", "vulkan")


@dataclass(frozen=True)
class Finding:
    code: str
    file: str
    line: int
    message: str

    def to_dict(self) -> dict[str, object]:
        return {
            "code": self.code,
            "file": self.file,
            "line": self.line,
            "message": self.message,
        }


def _check_drive_relative(raw: str) -> None:
    if "\x00" in raw:
        raise ValueError(f"path contains NUL byte: {raw!r}")
    # Reject Windows drive-relative paths like 'C:foo' (drive letter without slash).
    if len(raw) >= 2 and raw[0].isalpha() and raw[1] == ":" and (len(raw) == 2 or raw[2] not in ("/", "\\")):
        raise ValueError(f"drive-relative path forbidden: {raw!r}")


def _check_plain_path(path: Path) -> None:
    """Reject symlinks and Windows NTFS junctions/reparse points BEFORE resolving."""
    attrs = path.lstat()
    is_link = stat.S_ISLNK(attrs.st_mode)
    is_reparse = bool(getattr(attrs, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))
    if is_link or is_reparse:
        raise ValueError(f"symlink or reparse point forbidden: {path}")


def _check_no_symlink_components(path: Path, stop_at: Path | None = None) -> None:
    """Walk path components from leaf up to stop_at (or root) rejecting symlinks/reparse points."""
    cur = path
    stop_norm = stop_at.resolve() if stop_at is not None else None
    visited: set[Path] = set()
    while cur not in visited:
        visited.add(cur)
        if cur.exists() or cur.is_symlink():
            _check_plain_path(cur)
        if stop_norm is not None and cur.exists() and cur.resolve() == stop_norm:
            break
        parent = cur.parent
        if parent == cur:
            break
        cur = parent


def _strip_comments_and_strings(code: str, *, keep_strings: bool = False) -> str:
    """Strip C/C++/ObjC++/MSL comments (and optionally strings) while preserving line numbers."""
    out: list[str] = []
    i = 0
    n = len(code)
    while i < n:
        ch = code[i]
        nxt = code[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and code[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (code[i] == "*" and code[i + 1] == "/"):
                if code[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch in ('"', "'"):
            quote = ch
            if keep_strings:
                out.append(ch)
            else:
                out.append(" ")
            i += 1
            while i < n and code[i] != quote:
                if code[i] == "\\" and i + 1 < n:
                    if keep_strings:
                        out.append(code[i])
                        out.append(code[i + 1])
                    elif code[i + 1] == "\n":
                        out.append("\n")
                    i += 2
                    continue
                if keep_strings:
                    out.append(code[i])
                elif code[i] == "\n":
                    out.append("\n")
                i += 1
            if i < n:
                if keep_strings:
                    out.append(code[i])
                i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def _line_of_offset(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def _read_checked_bytes(path: Path, label: str, findings: list[Finding], stop_at: Path | None = None) -> bytes | None:
    try:
        _check_no_symlink_components(path, stop_at=stop_at)
    except (OSError, ValueError) as exc:
        findings.append(Finding("UNSAFE_PATH", label, 0, str(exc)))
        return None
    if not path.is_file():
        findings.append(Finding("MISSING_FILE", label, 0, f"required file missing: {path}"))
        return None
    return path.read_bytes()


def _extract_entry_signature(text: str, qualifier: str, return_type: str) -> tuple[str, str, int] | None:
    """Locate `<qualifier> <return_type> <name>(<balanced params>) {` and return (name, params, start_offset)."""
    head_re = re.compile(rf"\b{qualifier}\s+{return_type}\s+([A-Za-z_]\w*)\s*\(")
    m = head_re.search(text)
    if not m:
        return None
    name = m.group(1)
    idx = m.end()
    depth = 1
    n = len(text)
    while idx < n and depth > 0:
        ch = text[idx]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                break
        idx += 1
    if depth != 0:
        return None
    params = text[m.end():idx]
    rest = text[idx + 1:].lstrip()
    if not rest.startswith("{"):
        return None
    return name, params, m.start()


def audit_quad_metal_shader(
    shader_text: str,
    *,
    label: str = REL_SHADER,
    pipeline_text: str | None = None,
) -> tuple[list[Finding], dict[str, object]]:
    """Audit quad_metal.metal for MSL 2.4 / Apple3 compliance and pipeline ABI parity."""
    findings: list[Finding] = []
    meta: dict[str, object] = {}

    if not shader_text:
        findings.append(Finding("EMPTY_SHADER", label, 0, "quad_metal.metal is empty"))
        return findings, meta
    if "\x00" in shader_text or not shader_text.isascii():
        findings.append(Finding("NON_ASCII_SHADER", label, 1, "quad_metal.metal must be pure ASCII with no NULs"))

    stripped_keep_str = _strip_comments_and_strings(shader_text, keep_strings=True)
    stripped = _strip_comments_and_strings(shader_text, keep_strings=False)

    # Required MSL header and namespace.
    if not re.search(r"^\s*#\s*include\s*<metal_stdlib>\s*$", stripped_keep_str, re.MULTILINE):
        findings.append(Finding("MISSING_METAL_STDLIB", label, 1, "missing #include <metal_stdlib>"))
    if not re.search(r"\busing\s+namespace\s+metal\s*;", stripped):
        findings.append(Finding("MISSING_METAL_NAMESPACE", label, 1, "missing 'using namespace metal;'"))

    # Parse vertex [[attribute(N)]] fields.
    attr_re = re.compile(r"\b(float[234]?|int[234]?|uint[234]?|half[234]?)\s+([A-Za-z_]\w*)\s*\[\[\s*attribute\s*\(\s*(\d+)\s*\)\s*\]\]\s*;")
    parsed_attrs: dict[int, tuple[str, str]] = {}
    for m in attr_re.finditer(stripped):
        msl_type, name, idx_str = m.group(1), m.group(2), m.group(3)
        idx = int(idx_str)
        if idx in parsed_attrs:
            findings.append(Finding("DUPLICATE_VERTEX_ATTRIBUTE", label, _line_of_offset(stripped, m.start()),
                                    f"duplicate [[attribute({idx})]] declaration"))
        parsed_attrs[idx] = (msl_type, name)

    meta["vertexAttributes"] = {str(k): {"type": v[0], "name": v[1]} for k, v in sorted(parsed_attrs.items())}

    for expected_idx, (expected_msl_type, _rhi_fmt) in EXPECTED_VERTEX_ATTRIBUTES.items():
        if expected_idx not in parsed_attrs:
            findings.append(Finding("MISSING_VERTEX_ATTRIBUTE", label, 1,
                                    f"missing required vertex [[attribute({expected_idx})]] ({expected_msl_type})"))
        elif parsed_attrs[expected_idx][0] != expected_msl_type:
            findings.append(Finding("VERTEX_ATTRIBUTE_TYPE_MISMATCH", label, 1,
                                    f"attribute({expected_idx}) is {parsed_attrs[expected_idx][0]}, expected {expected_msl_type}"))
    for extra_idx in sorted(set(parsed_attrs) - set(EXPECTED_VERTEX_ATTRIBUTES)):
        findings.append(Finding("UNEXPECTED_VERTEX_ATTRIBUTE", label, 1,
                                f"unexpected extra vertex [[attribute({extra_idx})]] not in 48-byte Vertex ABI"))

    # Verify Varyings (position + flat bounds).
    if not re.search(r"\bfloat4\s+position\s*\[\[\s*position\s*\]\]\s*;", stripped):
        findings.append(Finding("MISSING_POSITION_VARYING", label, 1, "missing 'float4 position [[position]];'"))
    if not re.search(r"\bfloat4\s+bounds\s*\[\[\s*flat\s*\]\]\s*;", stripped):
        findings.append(Finding("MISSING_FLAT_BOUNDS", label, 1, "missing 'float4 bounds [[flat]];'"))

    # Parse vertex and fragment entry signatures and bindings (balanced parens for [[texture(0)]] etc.).
    vs_sig = _extract_entry_signature(stripped, "vertex", "QuadVaryings")
    ps_sig = _extract_entry_signature(stripped, "fragment", "float4")

    if vs_sig is None:
        findings.append(Finding("MISSING_VERTEX_ENTRY", label, 1, "missing 'vertex QuadVaryings vs(...)' entry point"))
    else:
        vs_name, vs_params, vs_start = vs_sig
        meta["vertexEntry"] = vs_name
        if vs_name != "vs":
            findings.append(Finding("VERTEX_ENTRY_NAME_MISMATCH", label, _line_of_offset(stripped, vs_start),
                                    f"vertex entry is '{vs_name}', expected 'vs' to match pipeline.cpp"))
        if "[[stage_in]]" not in vs_params:
            findings.append(Finding("MISSING_VERTEX_STAGE_IN", label, _line_of_offset(stripped, vs_start),
                                    "vertex entry must consume QuadVertex via [[stage_in]]"))
        for bmatch in re.finditer(r"\[\[\s*(buffer|texture|sampler)\s*\(\s*(\d+)\s*\)\s*\]\]", vs_params):
            kind, idx = bmatch.group(1), int(bmatch.group(2))
            findings.append(Finding("UNEXPECTED_VERTEX_BINDING", label, _line_of_offset(stripped, vs_start),
                                    f"vertex entry declares unexpected [[{kind}({idx})]] (vertex stage must have 0 resource bindings; buffers 0..1 reserved for vertex streams)"))

    if ps_sig is None:
        findings.append(Finding("MISSING_FRAGMENT_ENTRY", label, 1, "missing 'fragment float4 ps(...)' entry point"))
    else:
        ps_name, ps_params, ps_start = ps_sig
        meta["fragmentEntry"] = ps_name
        if ps_name != "ps":
            findings.append(Finding("FRAGMENT_ENTRY_NAME_MISMATCH", label, _line_of_offset(stripped, ps_start),
                                    f"fragment entry is '{ps_name}', expected 'ps' to match pipeline.cpp"))
        if "[[stage_in]]" not in ps_params:
            findings.append(Finding("MISSING_FRAGMENT_STAGE_IN", label, _line_of_offset(stripped, ps_start),
                                    "fragment entry must consume QuadVaryings via [[stage_in]]"))
        frag_bindings = [(m.group(1), int(m.group(2)))
                         for m in re.finditer(r"\[\[\s*(buffer|texture|sampler)\s*\(\s*(\d+)\s*\)\s*\]\]", ps_params)]
        meta["fragmentBindings"] = [{"kind": k, "index": i} for k, i in frag_bindings]
        if frag_bindings != [("texture", 0)]:
            findings.append(Finding("FRAGMENT_BINDING_MISMATCH", label, _line_of_offset(stripped, ps_start),
                                    f"fragment bindings are {frag_bindings!r}, expected [('texture', 0)] only (no sampler/buffer)"))
        if not re.search(r"\btexture2d\s*<\s*float(?:\s*,\s*access::sample)?\s*>\s+uTexture\s*\[\[\s*texture\s*\(\s*0\s*\)\s*\]\]",
                         ps_params):
            findings.append(Finding("MISSING_FRAGMENT_TEXTURE_DECL", label, _line_of_offset(stripped, ps_start),
                                    "fragment entry must declare 'texture2d<float, access::sample> uTexture [[texture(0)]]'"))

    # Verify NDC position output and exact texel read.
    if not re.search(r"\bout\.position\s*=\s*float4\s*\(\s*in\.clipXY\s*,\s*0\.0f?\s*,\s*1\.0f?\s*\)\s*;", stripped):
        findings.append(Finding("NDC_POSITION_MISMATCH", label, 1,
                                "vertex shader must emit 'out.position = float4(in.clipXY, 0.0f, 1.0f);'"))
    if not re.search(r"\bclamp\s*\(\s*floor\s*\(\s*in\.pixel\s*\)\s*,\s*in\.bounds\.xy\s*,\s*in\.bounds\.zw\s*\)", stripped):
        findings.append(Finding("TEXEL_CLAMP_MISMATCH", label, 1,
                                "fragment shader must clamp floor(in.pixel) to [in.bounds.xy, in.bounds.zw]"))
    if not re.search(r"\buTexture\.read\s*\(\s*uint2\s*\(\s*texel\s*\)\s*,\s*0\s*\)\s*\*\s*in\.tint", stripped):
        findings.append(Finding("TEXEL_READ_MISMATCH", label, 1,
                                "fragment shader must sample via uTexture.read(uint2(texel), 0) * in.tint"))

    # Scan for forbidden MSL 3.x / Apple4+ / non-Metal patterns.
    for code, pat, msg in FORBIDDEN_MSL_PATTERNS:
        m = pat.search(stripped)
        if m:
            findings.append(Finding(code, label, _line_of_offset(stripped, m.start()), msg))

    # Cross-check against pipeline.cpp if provided.
    if pipeline_text is not None:
        pipe_clean = _strip_comments_and_strings(pipeline_text, keep_strings=True)
        if "static_assert(sizeof(Vertex) == 48" not in pipe_clean:
            findings.append(Finding("PIPELINE_VERTEX_STRIDE_MISMATCH", REL_PIPELINE, 1,
                                    "pipeline.cpp missing 48-byte Vertex stride static_assert"))
        if "VertexBufferLayout buffer{0, sizeof(Vertex), false}" not in pipe_clean:
            findings.append(Finding("PIPELINE_VERTEX_BUFFER_SLOT_MISMATCH", REL_PIPELINE, 1,
                                    "pipeline.cpp must bind quad vertices at buffer slot 0"))
        for idx, (_msl_type, rhi_fmt) in EXPECTED_VERTEX_ATTRIBUTES.items():
            pat = re.compile(rf"\{{\s*{idx}\s*,\s*0\s*,\s*rhi::VertexFormat::{rhi_fmt}\s*,")
            if not pat.search(pipe_clean):
                findings.append(Finding("PIPELINE_ATTRIBUTE_PARITY_MISMATCH", REL_PIPELINE, 1,
                                        f"pipeline.cpp missing VertexAttribute location {idx} slot 0 {rhi_fmt}"))
        if 'kVertexEntry = "vs"' not in pipe_clean or 'kFragmentEntry = "ps"' not in pipe_clean:
            findings.append(Finding("PIPELINE_ENTRY_PARITY_MISMATCH", REL_PIPELINE, 1,
                                    "pipeline.cpp Metal entries must match quad_metal.metal ('vs' / 'ps')"))
        if not re.search(r"\{\s*rhi::ShaderStage::Fragment\s*,\s*0u?\s*,\s*0u?\s*,\s*0u?\s*,\s*"
                         r"rhi::BindingType::SampledTexture\s*,\s*0u?\s*\}", pipe_clean):
            findings.append(Finding("PIPELINE_METAL_BINDING_MISMATCH", REL_PIPELINE, 1,
                                    "pipeline.cpp PipelineMetalBinding must map Fragment (0,0) SampledTexture -> index 0"))
        if not re.search(r"\{\s*0u?\s*,\s*0u?\s*,\s*0u?\s*,\s*2u?\s*,\s*0u?\s*\}", pipe_clean):
            findings.append(Finding("PIPELINE_METAL_REMAP_MISMATCH", REL_PIPELINE, 1,
                                    "pipeline.cpp MetalBindingRemap must map (0,0,0,kind=2,index=0)"))

    return findings, meta


def _audit_zero_stl(text: str, label: str, findings: list[Finding]) -> None:
    for lineno, raw_line in enumerate(text.splitlines(), start=1):
        stripped = raw_line.strip()
        if stripped.startswith("//") or stripped.startswith("/*"):
            continue
        m = re.match(r'#\s*(?:include|import)\s*[<"]([^>"]+)[>"]', stripped)
        if m:
            hdr = m.group(1).strip()
            if hdr in FORBIDDEN_STL_HEADERS:
                findings.append(Finding("STL_HEADER_FORBIDDEN", label, lineno,
                                        f"ADR-0012 forbids STL header <{hdr}>"))
    joined = re.sub(r"\\\r?\n", "", text)
    cleaned = _strip_comments_and_strings(joined, keep_strings=False)
    for lineno, line in enumerate(cleaned.splitlines(), start=1):
        if re.search(r"\busing\s+namespace\s+std\b", line):
            findings.append(Finding("STL_USING_NAMESPACE", label, lineno,
                                    "ADR-0012 forbids 'using namespace std'"))
        if re.search(r"^\s*import\s+std(?:\.compat)?\s*;", line):
            findings.append(Finding("STL_MODULE_IMPORT", label, lineno,
                                    "ADR-0012 forbids C++20 'import std'"))
        for m in re.finditer(r"\bstd\s*::\s*([A-Za-z_][A-Za-z0-9_]*)", line):
            sym = m.group(1)
            if sym in ALLOWED_STD_PRIMITIVES or sym.startswith(ALLOWED_STD_PREFIXES):
                continue
            findings.append(Finding("STL_SYMBOL_FORBIDDEN", label, lineno,
                                    f"ADR-0012 forbids STL symbol std::{sym}"))


def audit_metal_backend(backend_text: str, *, label: str = REL_BACKEND) -> tuple[list[Finding], dict[str, object]]:
    """Audit metal.mm for ADR-0031 iOS 15/Apple3 parity, BGRA8 format, zero STL, and forbidden APIs."""
    findings: list[Finding] = []
    meta: dict[str, object] = {}

    if not backend_text:
        findings.append(Finding("EMPTY_BACKEND", label, 0, "metal.mm is empty"))
        return findings, meta
    if "\x00" in backend_text or not backend_text.isascii():
        findings.append(Finding("NON_ASCII_BACKEND", label, 1, "metal.mm must be pure ASCII with no NULs"))

    _audit_zero_stl(backend_text, label, findings)

    stripped_keep_str = _strip_comments_and_strings(backend_text, keep_strings=True)
    stripped = _strip_comments_and_strings(backend_text, keep_strings=False)

    # Required iPhoneOS non-simulator guard.
    if not re.search(r"#\s*if\s+!TARGET_OS_IOS\s*\|\|\s*TARGET_OS_SIMULATOR", stripped_keep_str):
        findings.append(Finding("MISSING_IPHONEOS_GUARD", label, 1,
                                "metal.mm must guard against non-iOS and iOS Simulator (#if !TARGET_OS_IOS || TARGET_OS_SIMULATOR)"))

    # Required LIB backend hooks.
    required_hooks = (
        ("Status OpenBackend(", "OpenBackend"),
        ("void CloseBackend(", "CloseBackend"),
        ("Status ResizeTarget(", "ResizeTarget"),
        ("Status AcquireTarget(", "AcquireTarget"),
        ("Status PresentTarget(", "PresentTarget"),
        ("Status ReadPixels(", "ReadPixels"),
        ("bool ConfirmLost(", "ConfirmLost"),
        ("bool PollShutdown(", "PollShutdown"),
        ("backend.pollShutdown = PollShutdown;", "pollShutdown wiring"),
    )
    present_hooks: list[str] = []
    for token, hook_name in required_hooks:
        if token not in stripped_keep_str:
            findings.append(Finding("MISSING_BACKEND_HOOK", label, 1,
                                    f"metal.mm missing required LIB hook: {hook_name}"))
        else:
            present_hooks.append(hook_name)
    meta["hooksFound"] = len(present_hooks)

    # Pixel format, surface, framebufferOnly, main-thread, autoreleasepool, and readback checks.
    required_invariants = (
        ("MISSING_BGRA8_LAYER_FORMAT", "MTLPixelFormatBGRA8Unorm",
         "metal.mm must configure CAMetalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm"),
        ("MISSING_FRAMEBUFFER_ONLY_YES", "framebufferOnly = YES",
         "metal.mm must enforce CAMetalLayer.framebufferOnly = YES"),
        ("MISSING_RGBA8_LOGICAL_FORMAT", "rhi::Format::RGBA8Unorm",
         "metal.mm must advertise logical rhi::Format::RGBA8Unorm to MetalDevice"),
        ("MISSING_MAIN_THREAD_GUARD", "[NSThread isMainThread]",
         "metal.mm must guard CAMetalLayer/MetalDevice calls with [NSThread isMainThread]"),
        ("MISSING_AUTORELEASEPOOL", "@autoreleasepool",
         "metal.mm must wrap Metal/Objective-C work in @autoreleasepool"),
        ("MISSING_PRESENT_READBACK_GUARD", "rhi::TextureUsage::Present",
         "metal.mm must reject drawable textures as direct blit sources"),
        ("MISSING_CAPTURE_RESET", "ReleaseMetalCapture(backend)",
         "metal.mm must retire the old capture attachments on resize"),
    )
    for code, token, msg in required_invariants:
        if token not in stripped_keep_str:
            findings.append(Finding(code, label, 1, msg))

    # The host runner records the real RHI passes. The Objective-C++ bridge
    # itself is outside that executable, so separately guard its readback order.
    body = stripped.partition("Status ReadPixels(")[2].partition("bool ConfirmLost(")[0]
    capture_order = (
        "OwnsImage(*host, image)", "ticket.MatchesEpoch(image.epoch)", "ticket != host->device->LastSubmittedToken()",
        "source = backend.capture.texture", "source == image.texture", "rhi::TextureUsage::Present",
        "rhi::TextureUsage::CopySrc", "return Status::Unsupported", "host->device->WaitIdle()",
        "!host->device->IsComplete(ticket)", "host->device->Readback(source,",
    )
    for token in capture_order:
        _, found, body = body.partition(token)
        if not found:
            findings.append(Finding("INVALID_CAPTURE_ORDER", label, 1,
                                    f"Metal must read the completed offscreen frame before Present. Expected {token}"))
            break
    if re.search(r"\bReadback\s*\(\s*image\s*\.\s*texture\b", stripped):
        findings.append(Finding("DIRECT_DRAWABLE_READBACK", label, 1, "Never blit directly from the drawable"))

    # Forbidden APIs (OpenGLES, MoltenVK, runtime MSL compile, Apple4+/Metal3+/iOS 16+ APIs).
    for code, pat, msg in FORBIDDEN_BACKEND_PATTERNS:
        m = pat.search(stripped_keep_str if code == "FORBIDDEN_OPENGLES" else stripped)
        if m:
            findings.append(Finding(code, label, _line_of_offset(stripped_keep_str, m.start()), msg))

    return findings, meta


def audit_build_no_raw_metal_bundling(repo_root: Path) -> tuple[list[Finding], dict[str, object]]:
    """Audit CMakeLists.txt, NovaIos.csproj, platform_ios.py, and verify_ipa.py for no raw .metal bundling."""
    findings: list[Finding] = []
    checked: list[str] = []

    cmake_bytes = _read_checked_bytes(repo_root / REL_CMAKE, REL_CMAKE, findings, stop_at=repo_root)
    if cmake_bytes is not None:
        checked.append(REL_CMAKE)
        cmake_text = cmake_bytes.decode("utf-8", errors="replace")
        if "-std=ios-metal2.4" not in cmake_text:
            findings.append(Finding("CMAKE_MISSING_MSL24_FLAG", REL_CMAKE, 1,
                                    "CMakeLists.txt must compile quad_metal.metal with -std=ios-metal2.4"))
        if "-mios-version-min=" not in cmake_text:
            findings.append(Finding("CMAKE_MISSING_IOS_MIN_FLAG", REL_CMAKE, 1,
                                    "CMakeLists.txt must pass -mios-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}"))
        if re.search(r"install\s*\([^)]*(?:quad_metal\.metal|\.air)", cmake_text, re.DOTALL):
            findings.append(Finding("CMAKE_INSTALLS_RAW_METAL", REL_CMAKE, 1,
                                    "CMakeLists.txt must not install raw .metal or .air files"))

    csproj_path = repo_root / REL_CSPROJ
    if csproj_path.exists() or csproj_path.is_symlink():
        csproj_bytes = _read_checked_bytes(csproj_path, REL_CSPROJ, findings, stop_at=repo_root)
        if csproj_bytes is not None:
            checked.append(REL_CSPROJ)
            csproj_text = csproj_bytes.decode("utf-8", errors="replace")
            if re.search(r"<(?:BundleResource|Content)[^>]*Include\s*=\s*[\"'][^\"']*\.(?:metal|air)[\"']",
                         csproj_text, re.IGNORECASE):
                findings.append(Finding("CSPROJ_BUNDLES_RAW_METAL", REL_CSPROJ, 1,
                                        "NovaIos.csproj must never bundle raw .metal or .air files"))

    verify_path = repo_root / REL_VERIFY_IPA
    if verify_path.exists() or verify_path.is_symlink():
        verify_bytes = _read_checked_bytes(verify_path, REL_VERIFY_IPA, findings, stop_at=repo_root)
        if verify_bytes is not None:
            checked.append(REL_VERIFY_IPA)
            verify_text = verify_bytes.decode("utf-8", errors="replace")
            if '".metal"' not in verify_text or '".air"' not in verify_text:
                findings.append(Finding("VERIFY_IPA_MISSING_METAL_RULE", REL_VERIFY_IPA, 1,
                                        "verify_ipa.py must forbid raw .metal and .air files in .ipa/.app bundles"))

    builder_path = repo_root / REL_BUILDER
    if builder_path.exists() or builder_path.is_symlink():
        builder_bytes = _read_checked_bytes(builder_path, REL_BUILDER, findings, stop_at=repo_root)
        if builder_bytes is not None:
            checked.append(REL_BUILDER)
            builder_text = builder_bytes.decode("utf-8", errors="replace")
            if ".metal" not in builder_text:
                findings.append(Finding("BUILDER_MISSING_METAL_CHECK", REL_BUILDER, 1,
                                        "platform_ios.py must enforce no raw .metal files in packaged .ipa"))

    return findings, {"checkedBuildFiles": checked}


def _validate_entry_name(name: str, label: str, findings: list[Finding]) -> bool:
    if not name or "\\" in name or ":" in name or "\x00" in name or name.startswith("/"):
        findings.append(Finding("UNSAFE_IPA_ENTRY", label, 0, f"unsafe archive entry path: {name!r}"))
        return False
    parts = PurePosixPath(name).parts
    if ".." in parts or "." in parts:
        findings.append(Finding("IPA_PATH_TRAVERSAL", label, 0, f"path traversal in archive entry: {name!r}"))
        return False
    return True


def _check_bundle_entry(rel_name: str, payload: bytes | None, label: str, findings: list[Finding]) -> None:
    lower = rel_name.lower()
    if lower.endswith(FORBIDDEN_IPA_SHADER_SUFFIXES) or lower.endswith("quad_shaders.hpp"):
        findings.append(Finding("RAW_SHADER_IN_RELEASE_IPA", label, 0,
                                f"forbidden raw shader source/intermediate bundled in release layout: {rel_name}"))
    if lower.endswith(".dylib") or ".framework/" in lower:
        for tok in FORBIDDEN_IPA_BACKEND_TOKENS:
            if tok in lower:
                findings.append(Finding("FORBIDDEN_BACKEND_IN_IPA", label, 0,
                                        f"forbidden non-Metal backend artifact in release layout: {rel_name}"))
                break
    if lower.endswith(".metallib") and payload is not None:
        if len(payload) < 8 or payload[:4] != b"MTLB":
            findings.append(Finding("INVALID_METALLIB_IN_IPA", label, 0,
                                    f"bundled .metallib lacks valid 'MTLB' magic header: {rel_name}"))


def audit_ipa_layout(ipa_path_raw: str) -> tuple[list[Finding], dict[str, object]]:
    """Audit a release .ipa archive or unpacked .app directory for forbidden raw .metal/.air bundling."""
    findings: list[Finding] = []
    label = ipa_path_raw
    try:
        _check_drive_relative(ipa_path_raw)
        ipa_path = Path(ipa_path_raw)
        _check_plain_path(ipa_path)
    except (OSError, ValueError) as exc:
        findings.append(Finding("UNSAFE_IPA_PATH", label, 0, str(exc)))
        return findings, {"entriesChecked": 0}

    entries_checked = 0
    if ipa_path.is_file():
        if not zipfile.is_zipfile(ipa_path):
            findings.append(Finding("INVALID_IPA_ARCHIVE", label, 0, f"not a valid zip/.ipa archive: {ipa_path}"))
            return findings, {"entriesChecked": 0}
        with zipfile.ZipFile(ipa_path, "r") as zf:
            for info in zf.infolist():
                name = info.filename
                if not _validate_entry_name(name, label, findings):
                    continue
                if info.is_dir():
                    continue
                entries_checked += 1
                data = zf.read(info) if name.lower().endswith(".metallib") else None
                _check_bundle_entry(name, data, label, findings)
    elif ipa_path.is_dir():
        root_resolved = ipa_path.resolve()
        for entry in sorted(ipa_path.rglob("*")):
            try:
                _check_no_symlink_components(entry, stop_at=ipa_path)
            except (OSError, ValueError) as exc:
                findings.append(Finding("UNSAFE_APP_ENTRY", label, 0, str(exc)))
                continue
            if entry.is_dir():
                continue
            rel = entry.resolve().relative_to(root_resolved).as_posix()
            entries_checked += 1
            data = entry.read_bytes() if rel.lower().endswith(".metallib") else None
            _check_bundle_entry(rel, data, label, findings)
    else:
        findings.append(Finding("MISSING_IPA_PATH", label, 0, f"IPA/app path does not exist: {ipa_path}"))

    return findings, {"entriesChecked": entries_checked}


def run_audit(repo_root_raw: str | Path, *, ipa_path_raw: str | None = None) -> dict[str, object]:
    raw_root = str(repo_root_raw)
    _check_drive_relative(raw_root)
    repo_root = Path(raw_root)
    _check_plain_path(repo_root)
    if not repo_root.is_dir():
        raise ValueError(f"repo root directory does not exist: {repo_root}")

    findings: list[Finding] = []
    shader_bytes = _read_checked_bytes(repo_root / REL_SHADER, REL_SHADER, findings, stop_at=repo_root)
    backend_bytes = _read_checked_bytes(repo_root / REL_BACKEND, REL_BACKEND, findings, stop_at=repo_root)
    pipeline_bytes = _read_checked_bytes(repo_root / REL_PIPELINE, REL_PIPELINE, findings, stop_at=repo_root)

    shader_meta: dict[str, object] = {}
    if shader_bytes is not None:
        shader_text = shader_bytes.decode("latin-1")
        pipeline_text = pipeline_bytes.decode("latin-1") if pipeline_bytes is not None else None
        s_findings, shader_meta = audit_quad_metal_shader(shader_text, label=REL_SHADER, pipeline_text=pipeline_text)
        findings.extend(s_findings)

    backend_meta: dict[str, object] = {}
    if backend_bytes is not None:
        backend_text = backend_bytes.decode("latin-1")
        b_findings, backend_meta = audit_metal_backend(backend_text, label=REL_BACKEND)
        findings.extend(b_findings)

    build_findings, build_meta = audit_build_no_raw_metal_bundling(repo_root)
    findings.extend(build_findings)

    ipa_meta: dict[str, object] | None = None
    if ipa_path_raw is not None:
        i_findings, ipa_meta = audit_ipa_layout(ipa_path_raw)
        findings.extend(i_findings)

    ok = len(findings) == 0
    return {
        "status": "PASS" if ok else "FAIL",
        "verdict": "PASSED_OFFLINE_ONLY" if ok else "FAILED",
        "scope": "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED",
        "macOsExecuted": False,
        "iosDeviceExecuted": False,
        "findingCount": len(findings),
        "findings": [f.to_dict() for f in findings],
        "shader": shader_meta,
        "backend": backend_meta,
        "buildLayout": build_meta,
        "ipaLayout": ipa_meta,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", default=str(DEFAULT_REPO_ROOT),
                        help="Path to NovaEngine repository root")
    parser.add_argument("--ipa", default=None,
                        help="Optional release .ipa archive or .app directory to check for raw .metal/.air leaks")
    parser.add_argument("--json", action="store_true", help="Emit canonical JSON report to stdout")
    args = parser.parse_args(argv)

    try:
        report = run_audit(args.repo_root, ipa_path_raw=args.ipa)
    except ValueError as exc:
        err = {
            "status": "FAIL",
            "verdict": "FAILED",
            "scope": "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED",
            "macOsExecuted": False,
            "iosDeviceExecuted": False,
            "findingCount": 1,
            "findings": [{"code": "INVALID_INPUT", "file": str(args.repo_root), "line": 0, "message": str(exc)}],
        }
        if args.json:
            print(json.dumps(err, indent=2, sort_keys=True))
        else:
            print(f"NOVA_IOS_METAL_SHADERS FAIL: {exc}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        if report["status"] == "PASS":
            print(
                "NOVA_IOS_METAL_SHADERS PASS "
                "[HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED | "
                f"findings=0 | attrs={len(report['shader'].get('vertexAttributes', {}))} | "
                f"hooks={report['backend'].get('hooksFound', 0)} | "
                "macOS/Xcode27+iPhoneOS_arm64_NOT_EXECUTED]"
            )
        else:
            print(f"NOVA_IOS_METAL_SHADERS FAIL ({report['findingCount']} findings):", file=sys.stderr)
            for item in report["findings"]:
                print(f"  - [{item['code']}] {item['file']}:{item['line']}: {item['message']}", file=sys.stderr)
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
