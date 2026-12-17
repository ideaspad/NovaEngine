#include "backends/webgl2/webgl2_internal.hpp"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <GLES3/gl3.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/html5_webgl.h>
#endif

namespace nova::rhi::webgl2 {

using namespace detail;

namespace {

#if defined(__EMSCRIPTEN__)

template <size_t N>
void CopyGlString(char (&dst)[N], GLenum name) noexcept {
    const GLubyte* value = glGetString(name);
    if (value == nullptr) {
        dst[0] = '\0';
        return;
    }
    const char* text = reinterpret_cast<const char*>(value);
    const size_t length = strlen(text);
    const size_t copy = length >= N ? N - 1u : length;
    memcpy(dst, text, copy);
    dst[copy] = '\0';
}

bool ContainsAscii(const char* haystack, const char* needle) noexcept {
    if (haystack == nullptr || needle == nullptr) {
        return false;
    }
    const size_t needleLength = strlen(needle);
    if (needleLength == 0) {
        return true;
    }
    for (const char* cursor = haystack; *cursor != '\0'; ++cursor) {
        if (strncmp(cursor, needle, needleLength) == 0) {
            return true;
        }
    }
    return false;
}

void RefreshDrawingBufferSize(int contextHandle, WebGL2ContextInfo& info) noexcept {
    int width = 0;
    int height = 0;
    if (emscripten_webgl_get_drawing_buffer_size(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(contextHandle), &width,
                                                 &height) == EMSCRIPTEN_RESULT_SUCCESS) {
        info.drawingBufferWidth = width > 0 ? static_cast<u32>(width) : 0u;
        info.drawingBufferHeight = height > 0 ? static_cast<u32>(height) : 0u;
    }
}

void ProbeContext(int contextHandle, WebGL2ContextInfo& info) noexcept {
    CopyGlString(info.vendor, GL_VENDOR);
    CopyGlString(info.renderer, GL_RENDERER);
    CopyGlString(info.version, GL_VERSION);
    CopyGlString(info.shadingLanguageVersion, GL_SHADING_LANGUAGE_VERSION);
    info.isWebGL2 = ContainsAscii(info.version, "WebGL 2") || ContainsAscii(info.version, "OpenGL ES 3");
    info.contextLost = emscripten_is_webgl_context_lost(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(contextHandle)) != 0;
    RefreshDrawingBufferSize(contextHandle, info);

    glGetIntegerv(GL_MAX_TEXTURE_SIZE, reinterpret_cast<GLint*>(&info.maxTextureSize));
    glGetIntegerv(GL_MAX_CUBE_MAP_TEXTURE_SIZE, reinterpret_cast<GLint*>(&info.maxCubeMapTextureSize));
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, reinterpret_cast<GLint*>(&info.max3DTextureSize));
    glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, reinterpret_cast<GLint*>(&info.maxArrayTextureLayers));
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, reinterpret_cast<GLint*>(&info.maxTextureImageUnits));
    glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, reinterpret_cast<GLint*>(&info.maxVertexTextureImageUnits));
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, reinterpret_cast<GLint*>(&info.maxCombinedTextureImageUnits));
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, reinterpret_cast<GLint*>(&info.maxColorAttachments));
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, reinterpret_cast<GLint*>(&info.maxDrawBuffers));
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, reinterpret_cast<GLint*>(&info.maxVertexAttribs));
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, reinterpret_cast<GLint*>(&info.maxUniformBlockSize));
    glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, reinterpret_cast<GLint*>(&info.maxUniformBufferBindings));
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, reinterpret_cast<GLint*>(&info.uniformBufferOffsetAlignment));
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, reinterpret_cast<GLint*>(&info.maxRenderbufferSize));
    glGetIntegerv(GL_MAX_SAMPLES, reinterpret_cast<GLint*>(&info.maxSamples));
    glGetIntegerv(GL_MAX_VARYING_VECTORS, reinterpret_cast<GLint*>(&info.maxVaryingVectors));
    glGetIntegerv(GL_MAX_VERTEX_UNIFORM_VECTORS, reinterpret_cast<GLint*>(&info.maxVertexUniformVectors));
    glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_VECTORS, reinterpret_cast<GLint*>(&info.maxFragmentUniformVectors));
    glGetIntegerv(GL_MAX_ELEMENTS_INDICES, reinterpret_cast<GLint*>(&info.maxElementIndices));
    glGetIntegerv(GL_MAX_ELEMENTS_VERTICES, reinterpret_cast<GLint*>(&info.maxElementVertices));
    GLint64 maxElementIndex = 0;
    glGetInteger64v(GL_MAX_ELEMENT_INDEX, &maxElementIndex);
    info.maxElementIndex = maxElementIndex > 0 ? static_cast<u64>(maxElementIndex) : 0u;
    (void)DrainGlError();
}

DeviceCaps BuildWebGL2Caps(const WebGL2ContextInfo& info) noexcept {
    DeviceCaps caps;
    caps.backend = BackendType::WebGL2;
    caps.tier = DeviceTier::Tier0;
    caps.features = Feature::None;
    Limits& limits = caps.limits;
    limits.maxTextureDimension2D = static_cast<u32>(info.maxTextureSize);
    limits.maxTextureDimension3D = static_cast<u32>(info.max3DTextureSize);
    limits.maxTextureArrayLayers = static_cast<u32>(info.maxArrayTextureLayers);
    limits.maxBindGroups = kDefaultMaxBindGroups;
    limits.maxBindingsPerBindGroup =
            info.maxUniformBufferBindings > 0 ? static_cast<u32>(info.maxUniformBufferBindings)
                                              : kDefaultMaxBindingsPerBindGroup;
    u32 sampledLimit = 0;
    if (info.maxTextureImageUnits > 0 && info.maxVertexTextureImageUnits > 0) {
        sampledLimit = static_cast<u32>(info.maxTextureImageUnits < info.maxVertexTextureImageUnits
                                                ? info.maxTextureImageUnits
                                                : info.maxVertexTextureImageUnits);
    } else if (info.maxTextureImageUnits > 0) {
        sampledLimit = static_cast<u32>(info.maxTextureImageUnits);
    }
    limits.maxSampledTexturesPerShaderStage = sampledLimit;
    limits.maxColorAttachments = static_cast<u32>(info.maxColorAttachments);
    limits.maxVertexAttributes = static_cast<u32>(info.maxVertexAttribs);
    limits.maxVertexBuffers = info.maxVertexAttribs > 8 ? 8u : static_cast<u32>(info.maxVertexAttribs);
    limits.maxBufferSize = info.maxElementIndex > 0 ? info.maxElementIndex + 1u : (UINT64_C(1) << 32);
    limits.maxUniformBufferBindingSize =
            info.maxUniformBlockSize > 0 ? static_cast<u64>(info.maxUniformBlockSize) : 0u;
    limits.maxStorageBufferBindingSize = 0;
    limits.minUniformBufferOffsetAlignment =
            info.uniformBufferOffsetAlignment > 0 ? static_cast<u32>(info.uniformBufferOffsetAlignment) : 1u;
    limits.minStorageBufferOffsetAlignment = 0;
    limits.maxComputeWorkgroupSizeX = 0;
    limits.maxComputeWorkgroupSizeY = 0;
    limits.maxComputeWorkgroupSizeZ = 0;
    limits.maxPushConstantSize = 0;
    limits.maxBindlessResources = 0;
    return caps;
}

void DestroyWebGL2DeviceObject(WebGL2Device* object, void*) noexcept {
    if (object == nullptr) {
        return;
    }
    const AllocatorContext allocator = object->GetAllocatorContext();
    object->~WebGL2Device();
    (void)allocator.DeallocateRaw(object, sizeof(WebGL2Device), alignof(WebGL2Device));
}

#else

StringView NativeUnavailableMessage() noexcept {
    return StringView("WebGL2 context unavailable: native host build has no WebGL2 (requires Emscripten wasm32)");
}

Result<void> NativeUnavailable() noexcept {
    return Result<void>::Failure(
            Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"), NativeUnavailableMessage(), 0});
}

template <typename T>
Result<T> NativeUnavailableResult() noexcept {
    return Result<T>::Failure(
            Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"), NativeUnavailableMessage(), 0});
}

#endif

} // namespace

const WebGL2ContextInfo& WebGL2Device::GetContextInfo() const noexcept {
#if defined(__EMSCRIPTEN__)
    // Canvas resizes change the drawing buffer without recreating the context.
    if (m_contextHandle > 0 && !IsLost() && !IsContextLost()) {
        RefreshDrawingBufferSize(m_contextHandle, m_contextInfo);
    }
#endif
    return m_contextInfo;
}

#if defined(__EMSCRIPTEN__)
namespace {

u32 MapFilterToGlImpl(FilterMode filter) noexcept {
    return filter == FilterMode::Linear ? static_cast<u32>(GL_LINEAR) : static_cast<u32>(GL_NEAREST);
}

u32 MapMinFilterToGlImpl(FilterMode minFilter, FilterMode mipmapFilter) noexcept {
    if (mipmapFilter == FilterMode::Linear) {
        return minFilter == FilterMode::Linear ? static_cast<u32>(GL_LINEAR_MIPMAP_LINEAR)
                                               : static_cast<u32>(GL_NEAREST_MIPMAP_LINEAR);
    }
    return minFilter == FilterMode::Linear ? static_cast<u32>(GL_LINEAR) : static_cast<u32>(GL_NEAREST);
}

u32 MapAddressToGlImpl(AddressMode mode) noexcept {
    switch (mode) {
        case AddressMode::Repeat: return static_cast<u32>(GL_REPEAT);
        case AddressMode::MirrorRepeat: return static_cast<u32>(GL_MIRRORED_REPEAT);
        case AddressMode::ClampToEdge: return static_cast<u32>(GL_CLAMP_TO_EDGE);
    }
    return static_cast<u32>(GL_CLAMP_TO_EDGE);
}

u32 MapCompareToGlImpl(CompareOp compare) noexcept {
    switch (compare) {
        case CompareOp::Never: return static_cast<u32>(GL_NEVER);
        case CompareOp::Less: return static_cast<u32>(GL_LESS);
        case CompareOp::Equal: return static_cast<u32>(GL_EQUAL);
        case CompareOp::LessEqual: return static_cast<u32>(GL_LEQUAL);
        case CompareOp::Greater: return static_cast<u32>(GL_GREATER);
        case CompareOp::NotEqual: return static_cast<u32>(GL_NOTEQUAL);
        case CompareOp::GreaterEqual: return static_cast<u32>(GL_GEQUAL);
        case CompareOp::Always: return static_cast<u32>(GL_ALWAYS);
    }
    return static_cast<u32>(GL_ALWAYS);
}

u32 MapBlendFactorToGlImpl(BlendFactor factor) noexcept {
    switch (factor) {
        case BlendFactor::Zero: return static_cast<u32>(GL_ZERO);
        case BlendFactor::One: return static_cast<u32>(GL_ONE);
        case BlendFactor::SrcColor: return static_cast<u32>(GL_SRC_COLOR);
        case BlendFactor::OneMinusSrcColor: return static_cast<u32>(GL_ONE_MINUS_SRC_COLOR);
        case BlendFactor::SrcAlpha: return static_cast<u32>(GL_SRC_ALPHA);
        case BlendFactor::OneMinusSrcAlpha: return static_cast<u32>(GL_ONE_MINUS_SRC_ALPHA);
        case BlendFactor::DstColor: return static_cast<u32>(GL_DST_COLOR);
        case BlendFactor::OneMinusDstColor: return static_cast<u32>(GL_ONE_MINUS_DST_COLOR);
        case BlendFactor::DstAlpha: return static_cast<u32>(GL_DST_ALPHA);
        case BlendFactor::OneMinusDstAlpha: return static_cast<u32>(GL_ONE_MINUS_DST_ALPHA);
    }
    return static_cast<u32>(GL_ONE);
}

u32 MapBlendOpToGlImpl(BlendOp op) noexcept {
    switch (op) {
        case BlendOp::Add: return static_cast<u32>(GL_FUNC_ADD);
        case BlendOp::Subtract: return static_cast<u32>(GL_FUNC_SUBTRACT);
        case BlendOp::ReverseSubtract: return static_cast<u32>(GL_FUNC_REVERSE_SUBTRACT);
        case BlendOp::Min: return static_cast<u32>(GL_MIN);
        case BlendOp::Max: return static_cast<u32>(GL_MAX);
    }
    return static_cast<u32>(GL_FUNC_ADD);
}

u32 MapTopologyToGlImpl(PrimitiveTopology topology) noexcept {
    switch (topology) {
        case PrimitiveTopology::TriangleList: return static_cast<u32>(GL_TRIANGLES);
        case PrimitiveTopology::TriangleStrip: return static_cast<u32>(GL_TRIANGLE_STRIP);
        case PrimitiveTopology::LineList: return static_cast<u32>(GL_LINES);
        case PrimitiveTopology::PointList: return static_cast<u32>(GL_POINTS);
    }
    return static_cast<u32>(GL_TRIANGLES);
}

bool IsSamplerType(GLenum type) noexcept {
    return type == GL_SAMPLER_2D || type == GL_SAMPLER_3D || type == GL_SAMPLER_CUBE ||
           type == GL_SAMPLER_2D_ARRAY || type == GL_SAMPLER_2D_SHADOW || type == GL_SAMPLER_CUBE_SHADOW ||
           type == GL_SAMPLER_2D_ARRAY_SHADOW || type == GL_INT_SAMPLER_2D || type == GL_UNSIGNED_INT_SAMPLER_2D ||
           type == GL_INT_SAMPLER_3D || type == GL_UNSIGNED_INT_SAMPLER_3D ||
           type == GL_INT_SAMPLER_2D_ARRAY || type == GL_UNSIGNED_INT_SAMPLER_2D_ARRAY;
}

u32 FindFirstGlslLine(const char* log) noexcept {
    if (log == nullptr) {
        return 0;
    }
    const size_t length = strlen(log);
    for (size_t i = 0; i < length; ++i) {
        if (log[i] != ':') {
            continue;
        }
        size_t cursor = i + 1u;
        u32 value = 0;
        u32 digits = 0;
        while (cursor < length && log[cursor] >= '0' && log[cursor] <= '9') {
            value = value * 10u + static_cast<u32>(log[cursor] - '0');
            ++cursor;
            ++digits;
        }
        if (digits > 0 && cursor < length && log[cursor] == ':') {
            return value;
        }
    }
    return 0;
}

void ExtractSourceLine(StringView source, u32 lineNumber, char* out, size_t capacity) noexcept {
    if (capacity == 0) {
        return;
    }
    out[0] = '\0';
    if (lineNumber == 0 || source.Data() == nullptr) {
        return;
    }
    u32 line = 1;
    size_t start = 0;
    const size_t length = source.Size();
    for (size_t i = 0; i <= length; ++i) {
        const bool atEnd = i == length;
        if (atEnd || source.Data()[i] == '\n') {
            if (line == lineNumber) {
                size_t end = i;
                if (end > start && source.Data()[end - 1u] == '\r') {
                    --end;
                }
                size_t copy = end - start;
                if (copy >= capacity) {
                    copy = capacity - 1u;
                }
                memcpy(out, source.Data() + start, copy);
                out[copy] = '\0';
                return;
            }
            ++line;
            start = i + 1u;
        }
    }
}

} // namespace

bool MapGlFormat(Format format, GlFormatMapping& out) noexcept {
    out = GlFormatMapping{};
    switch (format) {
        case Format::R8Unorm:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_R8);
            out.format = static_cast<u32>(GL_RED);
            out.type = static_cast<u32>(GL_UNSIGNED_BYTE);
            out.components = 1;
            out.bytesPerPixel = 1;
            out.colorRenderable = true;
            return true;
        case Format::RG8Unorm:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_RG8);
            out.format = static_cast<u32>(GL_RG);
            out.type = static_cast<u32>(GL_UNSIGNED_BYTE);
            out.components = 2;
            out.bytesPerPixel = 2;
            out.colorRenderable = true;
            return true;
        case Format::RGBA8Unorm:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_RGBA8);
            out.format = static_cast<u32>(GL_RGBA);
            out.type = static_cast<u32>(GL_UNSIGNED_BYTE);
            out.components = 4;
            out.bytesPerPixel = 4;
            out.colorRenderable = true;
            return true;
        case Format::RGBA8Srgb:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_SRGB8_ALPHA8);
            out.format = static_cast<u32>(GL_RGBA);
            out.type = static_cast<u32>(GL_UNSIGNED_BYTE);
            out.components = 4;
            out.bytesPerPixel = 4;
            out.colorRenderable = true;
            return true;
        case Format::R16Float:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_R16F);
            out.format = static_cast<u32>(GL_RED);
            out.type = static_cast<u32>(GL_HALF_FLOAT);
            out.components = 1;
            out.bytesPerPixel = 2;
            return true;
        case Format::RG16Float:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_RG16F);
            out.format = static_cast<u32>(GL_RG);
            out.type = static_cast<u32>(GL_HALF_FLOAT);
            out.components = 2;
            out.bytesPerPixel = 4;
            return true;
        case Format::RGBA16Float:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_RGBA16F);
            out.format = static_cast<u32>(GL_RGBA);
            out.type = static_cast<u32>(GL_HALF_FLOAT);
            out.components = 4;
            out.bytesPerPixel = 8;
            return true;
        case Format::R32Float:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_R32F);
            out.format = static_cast<u32>(GL_RED);
            out.type = static_cast<u32>(GL_FLOAT);
            out.components = 1;
            out.bytesPerPixel = 4;
            return true;
        case Format::D16Unorm:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_DEPTH_COMPONENT24);
            out.format = static_cast<u32>(GL_DEPTH_COMPONENT);
            out.type = static_cast<u32>(GL_UNSIGNED_INT);
            out.depth = true;
            out.colorRenderable = true;
            return true;
        case Format::D24UnormS8Uint:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_DEPTH24_STENCIL8);
            out.format = static_cast<u32>(GL_DEPTH_STENCIL);
            out.type = static_cast<u32>(GL_UNSIGNED_INT_24_8);
            out.depth = true;
            out.stencil = true;
            out.colorRenderable = true;
            return true;
        case Format::D32Float:
            out.supported = true;
            out.internalFormat = static_cast<u32>(GL_DEPTH_COMPONENT32F);
            out.format = static_cast<u32>(GL_DEPTH_COMPONENT);
            out.type = static_cast<u32>(GL_FLOAT);
            out.depth = true;
            out.colorRenderable = true;
            return true;
        default:
            return false;
    }
}

u32 DrainGlError() noexcept {
    u32 first = 0;
    for (u32 i = 0; i < 16; ++i) {
        const GLenum error = glGetError();
        if (error == GL_NO_ERROR) {
            break;
        }
        if (first == 0) {
            first = static_cast<u32>(error);
        }
    }
    return first;
}

void SetDiag(Impl& impl, const char* text) noexcept {
    (void)impl.lastDiagnostic.TryAssign(StringView(text == nullptr ? "" : text));
}

void SetDiagGlError(Impl& impl, const char* what, u32 glError) noexcept {
    char buffer[384];
    snprintf(buffer, sizeof(buffer), "%s (GL error 0x%04X)", what == nullptr ? "WebGL2 operation failed" : what,
             glError);
    SetDiag(impl, buffer);
}

void SetDiagCompileFailure(Impl& impl, StringView source, const char* infoLog, bool linkFailure,
                           u32 glError) noexcept {
    char buffer[2048];
    const char* kind = linkFailure ? "WebGL2 program link failed" : "WebGL2 shader compile failed";
    if (glError != 0) {
        snprintf(buffer, sizeof(buffer), "%s (GL error 0x%04X): %.1500s", kind, glError,
                 infoLog != nullptr ? infoLog : "");
    } else {
        snprintf(buffer, sizeof(buffer), "%s: %.1500s", kind, infoLog != nullptr ? infoLog : "");
    }
    const u32 line = FindFirstGlslLine(infoLog);
    if (line > 0) {
        char sourceLine[160];
        ExtractSourceLine(source, line, sourceLine, sizeof(sourceLine));
        const size_t used = strlen(buffer);
        if (used + 2 < sizeof(buffer)) {
            snprintf(buffer + used, sizeof(buffer) - used, " [source line %u: %.120s]", line,
                     sourceLine[0] == '\0' ? "<unavailable>" : sourceLine);
        }
    }
    SetDiag(impl, buffer);
}

void ResetStateCache(Impl& impl, bool countInvalidation) noexcept {
    impl.state.knownBlend = false;
    impl.state.blendEnabled = false;
    impl.state.blendSrcRGB = 0;
    impl.state.blendDstRGB = 0;
    impl.state.blendSrcAlpha = 0;
    impl.state.blendDstAlpha = 0;
    impl.state.blendEqRGB = 0;
    impl.state.blendEqAlpha = 0;
    impl.state.knownColorMask = false;
    impl.state.colorMask = 0x0F;
    impl.state.knownDepthTest = false;
    impl.state.depthTest = false;
    impl.state.depthFunc = 0;
    impl.state.knownDepthMask = false;
    impl.state.depthMask = true;
    impl.state.knownCull = false;
    impl.state.cullEnabled = false;
    impl.state.cullFace = 0;
    impl.state.frontFace = 0;
    impl.state.knownScissor = false;
    impl.state.scissorEnabled = false;
    impl.state.scissorX = 0;
    impl.state.scissorY = 0;
    impl.state.scissorW = 0;
    impl.state.scissorH = 0;
    impl.state.knownViewport = false;
    impl.state.viewportX = 0;
    impl.state.viewportY = 0;
    impl.state.viewportW = 0;
    impl.state.viewportH = 0;
    impl.state.minDepth = 0.0f;
    impl.state.maxDepth = 1.0f;
    impl.state.knownProgram = false;
    impl.state.program = 0;
    if (countInvalidation) {
        ++impl.state.stats.invalidations;
    }
}

void ApplyProgram(Impl& impl, u32 program) noexcept {
    if (impl.state.knownProgram && impl.state.program == program) {
        ++impl.state.stats.programSkips;
        return;
    }
    glUseProgram(static_cast<GLuint>(program));
    impl.state.knownProgram = true;
    impl.state.program = program;
    ++impl.state.stats.programApplies;
}

void SetColorMaskDirect(Impl& impl, u8 mask) noexcept {
    if (impl.state.knownColorMask && impl.state.colorMask == mask) {
        return;
    }
    glColorMask((mask & 1u) != 0u ? GL_TRUE : GL_FALSE, (mask & 2u) != 0u ? GL_TRUE : GL_FALSE,
                (mask & 4u) != 0u ? GL_TRUE : GL_FALSE, (mask & 8u) != 0u ? GL_TRUE : GL_FALSE);
    impl.state.knownColorMask = true;
    impl.state.colorMask = mask;
}

void SetDepthMaskDirect(Impl& impl, bool writeEnabled) noexcept {
    if (impl.state.knownDepthMask && impl.state.depthMask == writeEnabled) {
        return;
    }
    glDepthMask(writeEnabled ? GL_TRUE : GL_FALSE);
    impl.state.knownDepthMask = true;
    impl.state.depthMask = writeEnabled;
}

void ApplyBlendState(Impl& impl, const BlendState& blend, u8 writeMask) noexcept {
    const u32 srcRGB = MapBlendFactorToGlImpl(blend.color.srcFactor);
    const u32 dstRGB = MapBlendFactorToGlImpl(blend.color.dstFactor);
    const u32 eqRGB = MapBlendOpToGlImpl(blend.color.operation);
    const u32 srcA = MapBlendFactorToGlImpl(blend.alpha.srcFactor);
    const u32 dstA = MapBlendFactorToGlImpl(blend.alpha.dstFactor);
    const u32 eqA = MapBlendOpToGlImpl(blend.alpha.operation);
    const bool blendChanged = !impl.state.knownBlend || impl.state.blendEnabled != blend.enabled ||
                              (blend.enabled && (impl.state.blendSrcRGB != srcRGB ||
                                                 impl.state.blendDstRGB != dstRGB ||
                                                 impl.state.blendSrcAlpha != srcA ||
                                                 impl.state.blendDstAlpha != dstA ||
                                                 impl.state.blendEqRGB != eqRGB ||
                                                 impl.state.blendEqAlpha != eqA));
    const bool maskChanged = !impl.state.knownColorMask || impl.state.colorMask != writeMask;
    if (!blendChanged && !maskChanged) {
        ++impl.state.stats.blendSkips;
        return;
    }
    if (blendChanged) {
        if (blend.enabled) {
            glEnable(GL_BLEND);
            glBlendFuncSeparate(static_cast<GLenum>(srcRGB), static_cast<GLenum>(dstRGB),
                                static_cast<GLenum>(srcA), static_cast<GLenum>(dstA));
            glBlendEquationSeparate(static_cast<GLenum>(eqRGB), static_cast<GLenum>(eqA));
        } else {
            glDisable(GL_BLEND);
        }
        impl.state.knownBlend = true;
        impl.state.blendEnabled = blend.enabled;
        impl.state.blendSrcRGB = srcRGB;
        impl.state.blendDstRGB = dstRGB;
        impl.state.blendSrcAlpha = srcA;
        impl.state.blendDstAlpha = dstA;
        impl.state.blendEqRGB = eqRGB;
        impl.state.blendEqAlpha = eqA;
    }
    if (maskChanged) {
        glColorMask((writeMask & 1u) != 0u ? GL_TRUE : GL_FALSE, (writeMask & 2u) != 0u ? GL_TRUE : GL_FALSE,
                    (writeMask & 4u) != 0u ? GL_TRUE : GL_FALSE, (writeMask & 8u) != 0u ? GL_TRUE : GL_FALSE);
        impl.state.knownColorMask = true;
        impl.state.colorMask = writeMask;
    }
    ++impl.state.stats.blendApplies;
}

void ApplyDepthState(Impl& impl, const GlPipelineEntry& pipeline) noexcept {
    const bool depthEnabled = pipeline.depthFormat != Format::Undefined;
    const u32 depthFunc =
            depthEnabled ? MapCompareToGlImpl(pipeline.depthCompare) : static_cast<u32>(GL_ALWAYS);
    const bool testChanged = !impl.state.knownDepthTest || impl.state.depthTest != depthEnabled ||
                             (depthEnabled && impl.state.depthFunc != depthFunc);
    bool maskChanged = false;
    if (depthEnabled) {
        maskChanged = !impl.state.knownDepthMask || impl.state.depthMask != pipeline.depthWriteEnabled;
    }
    if (!testChanged && !maskChanged) {
        ++impl.state.stats.depthSkips;
        return;
    }
    if (testChanged) {
        if (depthEnabled) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(static_cast<GLenum>(depthFunc));
        } else {
            glDisable(GL_DEPTH_TEST);
        }
        impl.state.knownDepthTest = true;
        impl.state.depthTest = depthEnabled;
        impl.state.depthFunc = depthFunc;
    }
    if (maskChanged) {
        glDepthMask(pipeline.depthWriteEnabled ? GL_TRUE : GL_FALSE);
        impl.state.knownDepthMask = true;
        impl.state.depthMask = pipeline.depthWriteEnabled;
    }
    ++impl.state.stats.depthApplies;
}

void ApplyCullState(Impl& impl, const GlPipelineEntry& pipeline) noexcept {
    const bool enabled = pipeline.cullMode != static_cast<u8>(CullMode::None);
    u32 cullFace = static_cast<u32>(GL_BACK);
    if (pipeline.cullMode == static_cast<u8>(CullMode::Front)) {
        cullFace = static_cast<u32>(GL_FRONT);
    }
    const u32 frontFace = pipeline.frontFace == static_cast<u8>(FrontFace::Clockwise)
                                  ? static_cast<u32>(GL_CW)
                                  : static_cast<u32>(GL_CCW);
    if (impl.state.knownCull && impl.state.cullEnabled == enabled &&
        (!enabled || (impl.state.cullFace == cullFace && impl.state.frontFace == frontFace))) {
        ++impl.state.stats.cullSkips;
        return;
    }
    if (enabled) {
        glEnable(GL_CULL_FACE);
        glCullFace(static_cast<GLenum>(cullFace));
        glFrontFace(static_cast<GLenum>(frontFace));
    } else {
        glDisable(GL_CULL_FACE);
    }
    impl.state.knownCull = true;
    impl.state.cullEnabled = enabled;
    impl.state.cullFace = cullFace;
    impl.state.frontFace = frontFace;
    ++impl.state.stats.cullApplies;
}

void ApplyScissorState(Impl& impl, bool enabled, i32 x, i32 y, i32 width, i32 height) noexcept {
    if (impl.state.knownScissor && impl.state.scissorEnabled == enabled &&
        (!enabled || (impl.state.scissorX == x && impl.state.scissorY == y &&
                      impl.state.scissorW == width && impl.state.scissorH == height))) {
        ++impl.state.stats.scissorSkips;
        return;
    }
    if (enabled) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(x, y, width, height);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    impl.state.knownScissor = true;
    impl.state.scissorEnabled = enabled;
    impl.state.scissorX = x;
    impl.state.scissorY = y;
    impl.state.scissorW = width;
    impl.state.scissorH = height;
    ++impl.state.stats.scissorApplies;
}

void ApplyViewportState(Impl& impl, i32 x, i32 y, i32 width, i32 height, float minDepth,
                        float maxDepth) noexcept {
    if (impl.state.knownViewport && impl.state.viewportX == x && impl.state.viewportY == y &&
        impl.state.viewportW == width && impl.state.viewportH == height &&
        impl.state.minDepth == minDepth && impl.state.maxDepth == maxDepth) {
        ++impl.state.stats.viewportSkips;
        return;
    }
    glViewport(x, y, width, height);
    glDepthRangef(minDepth, maxDepth);
    impl.state.knownViewport = true;
    impl.state.viewportX = x;
    impl.state.viewportY = y;
    impl.state.viewportW = width;
    impl.state.viewportH = height;
    impl.state.minDepth = minDepth;
    impl.state.maxDepth = maxDepth;
    ++impl.state.stats.viewportApplies;
}

bool InitializeGlRuntime(WebGL2Device& device, Impl& impl) noexcept {
    if (!impl.buffers.Reserve(64) || !impl.textures.Reserve(64) || !impl.samplers.Reserve(32) ||
        !impl.shaders.Reserve(64) || !impl.pipelines.Reserve(64) || !impl.fbos.Reserve(32) ||
        !impl.inFlightSyncs.Reserve(32)) {
        SetDiag(impl, "WebGL2 runtime reserve failed");
        return false;
    }
    impl.buffers.Clear();
    impl.textures.Clear();
    impl.samplers.Clear();
    impl.shaders.Clear();
    impl.pipelines.Clear();
    impl.fbos.Clear();
    impl.inFlightSyncs.Clear();
    impl.syncFaulted = false;
    impl.syncStats.inFlightBatches = 0u;
    impl.syncStats.syncFaulted = false;
    impl.forcedFenceTimeoutPolls = 0u;
    impl.failNextFenceWait = false;
    impl.failNextFenceCreate = false;
    impl.vao = 0;
    impl.tempFbo = 0;
    impl.boundFbo = 0;
    impl.enabledAttribMask = 0;
    impl.lastUnpackAlignment = 4;
    impl.lastGlError = 0;
    ResetStateCache(impl, false);
    glGenVertexArrays(1, &impl.vao);
    glGenFramebuffers(1, &impl.tempFbo);
    if (impl.vao == 0) {
        SetDiag(impl, "WebGL2 vertex array object creation failed");
        return false;
    }
    glBindVertexArray(impl.vao);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    const u32 error = DrainGlError();
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 runtime initialization failed", error);
        return false;
    }
    (void)device;
    impl.runtimeReady = true;
    return true;
}

void DestroyGlObjectsAndRuntime(Impl& impl) noexcept {
    for (size_t i = 0; i < impl.buffers.Size(); ++i) {
        GlBufferEntry* entry = impl.buffers.TryGet(i);
        if (entry != nullptr && entry->glBuffer != 0) {
            GLuint id = entry->glBuffer;
            glDeleteBuffers(1, &id);
        }
    }
    for (size_t i = 0; i < impl.textures.Size(); ++i) {
        GlTextureEntry* entry = impl.textures.TryGet(i);
        if (entry != nullptr && entry->glTexture != 0) {
            GLuint id = entry->glTexture;
            glDeleteTextures(1, &id);
        }
    }
    for (size_t i = 0; i < impl.samplers.Size(); ++i) {
        GlSamplerEntry* entry = impl.samplers.TryGet(i);
        if (entry != nullptr && entry->glSampler != 0) {
            GLuint id = entry->glSampler;
            glDeleteSamplers(1, &id);
        }
    }
    for (size_t i = 0; i < impl.shaders.Size(); ++i) {
        GlShaderEntry* entry = impl.shaders.TryGet(i);
        if (entry != nullptr && entry->glShader != 0) {
            glDeleteShader(static_cast<GLuint>(entry->glShader));
        }
    }
    for (size_t i = 0; i < impl.pipelines.Size(); ++i) {
        GlPipelineEntry* entry = impl.pipelines.TryGet(i);
        if (entry != nullptr && entry->glProgram != 0) {
            glDeleteProgram(static_cast<GLuint>(entry->glProgram));
        }
    }
    for (size_t i = 0; i < impl.fbos.Size(); ++i) {
        GlFboEntry* entry = impl.fbos.TryGet(i);
        if (entry != nullptr && entry->glFbo != 0) {
            GLuint id = entry->glFbo;
            glDeleteFramebuffers(1, &id);
        }
    }
    for (size_t i = 0; i < impl.inFlightSyncs.Size(); ++i) {
        GlInFlightSync* entry = impl.inFlightSyncs.TryGet(i);
        if (entry != nullptr && entry->sync != nullptr) {
            glDeleteSync(static_cast<GLsync>(entry->sync));
            ++impl.syncStats.fencesDeleted;
        }
    }
    impl.inFlightSyncs.Clear();
    impl.syncStats.inFlightBatches = 0u;
    impl.syncStats.syncFaulted = false;
    impl.syncFaulted = false;
    if (impl.vao != 0) {
        GLuint id = impl.vao;
        glDeleteVertexArrays(1, &id);
    }
    if (impl.tempFbo != 0) {
        GLuint id = impl.tempFbo;
        glDeleteFramebuffers(1, &id);
    }
    impl.buffers.Clear();
    impl.textures.Clear();
    impl.samplers.Clear();
    impl.shaders.Clear();
    impl.pipelines.Clear();
    impl.fbos.Clear();
    impl.vao = 0;
    impl.tempFbo = 0;
    impl.boundFbo = 0;
    impl.runtimeReady = false;
}

void ClearGlMapsWithoutDelete(Impl& impl) noexcept {
    impl.buffers.Clear();
    impl.textures.Clear();
    impl.samplers.Clear();
    impl.shaders.Clear();
    impl.pipelines.Clear();
    impl.fbos.Clear();
    impl.inFlightSyncs.Clear();
    impl.syncFaulted = false;
    impl.syncStats.inFlightBatches = 0u;
    impl.syncStats.syncFaulted = false;
    impl.forcedFenceTimeoutPolls = 0u;
    impl.failNextFenceWait = false;
    impl.failNextFenceCreate = false;
    impl.vao = 0;
    impl.tempFbo = 0;
    impl.boundFbo = 0;
    impl.enabledAttribMask = 0;
    impl.lastGlError = 0;
    impl.runtimeReady = false;
    ResetStateCache(impl, false);
}

bool CompileGlShader(u32& outShader, StringView source, ShaderStage stage, Impl& impl) noexcept {
    outShader = 0;
    if (source.Data() == nullptr || source.Size() == 0) {
        SetDiag(impl, "shader source is empty");
        return false;
    }
    const GLenum glStage = stage == ShaderStage::Vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
    const GLuint shader = glCreateShader(glStage);
    if (shader == 0) {
        SetDiag(impl, "glCreateShader failed");
        return false;
    }
    const GLchar* text = source.Data();
    const GLint length = static_cast<GLint>(source.Size());
    glShaderSource(shader, 1, &text, &length);
    glCompileShader(shader);
    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    const u32 error = DrainGlError();
    if (compiled == 0 || error != 0) {
        char info[1024];
        GLsizei written = 0;
        glGetShaderInfoLog(shader, static_cast<GLsizei>(sizeof(info)), &written, info);
        if (written < 0) {
            written = 0;
        }
        if (static_cast<size_t>(written) >= sizeof(info)) {
            written = static_cast<GLsizei>(sizeof(info) - 1u);
        }
        info[written] = '\0';
        (void)DrainGlError();
        SetDiagCompileFailure(impl, source, info, false, error);
        glDeleteShader(shader);
        (void)DrainGlError();
        return false;
    }
    outShader = static_cast<u32>(shader);
    return true;
}

bool LinkGlProgram(u32& outProgram, u32 vertexShader, u32 fragmentShader, Impl& impl, StringView vertexSource,
                   StringView fragmentSource) noexcept {
    outProgram = 0;
    const GLuint program = glCreateProgram();
    if (program == 0) {
        SetDiag(impl, "glCreateProgram failed");
        return false;
    }
    glAttachShader(program, static_cast<GLuint>(vertexShader));
    glAttachShader(program, static_cast<GLuint>(fragmentShader));
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    const u32 error = DrainGlError();
    if (linked == 0 || error != 0) {
        char info[1024];
        GLsizei written = 0;
        glGetProgramInfoLog(program, static_cast<GLsizei>(sizeof(info)), &written, info);
        if (written < 0) {
            written = 0;
        }
        if (static_cast<size_t>(written) >= sizeof(info)) {
            written = static_cast<GLsizei>(sizeof(info) - 1u);
        }
        info[written] = '\0';
        (void)DrainGlError();
        StringView diagnosticSource = vertexSource;
        u32 line = FindFirstGlslLine(info);
        if (line == 0) {
            diagnosticSource = fragmentSource;
        }
        SetDiagCompileFailure(impl, diagnosticSource, info, true, error);
        glDeleteProgram(program);
        (void)DrainGlError();
        return false;
    }
    outProgram = static_cast<u32>(program);
    return true;
}

void InsertSamplerUniform(GlPipelineEntry& pipeline, const char* name, i32 location) noexcept {
    if (pipeline.samplerUniformCount >= 16) {
        return;
    }
    u32 position = pipeline.samplerUniformCount;
    while (position > 0 && strcmp(pipeline.samplerUniforms[position - 1u].name, name) > 0) {
        pipeline.samplerUniforms[position] = pipeline.samplerUniforms[position - 1u];
        --position;
    }
    GlSamplerUniform item;
    const size_t length = strlen(name);
    const size_t copy = length >= sizeof(item.name) ? sizeof(item.name) - 1u : length;
    memcpy(item.name, name, copy);
    item.name[copy] = '\0';
    item.location = location;
    pipeline.samplerUniforms[position] = item;
    ++pipeline.samplerUniformCount;
}

void InsertUniformBlock(GlPipelineEntry& pipeline, const char* name, u32 index, u32 dataSize) noexcept {
    if (pipeline.blockCount >= 8) {
        return;
    }
    u32 position = pipeline.blockCount;
    while (position > 0 && strcmp(pipeline.blocks[position - 1u].name, name) > 0) {
        pipeline.blocks[position] = pipeline.blocks[position - 1u];
        --position;
    }
    GlUniformBlock block;
    const size_t length = strlen(name);
    const size_t copy = length >= sizeof(block.name) ? sizeof(block.name) - 1u : length;
    memcpy(block.name, name, copy);
    block.name[copy] = '\0';
    block.index = index;
    block.dataSize = dataSize;
    block.glBindingPoint = 0;
    pipeline.blocks[position] = block;
    ++pipeline.blockCount;
}

bool IsIntegerAttribType(GLenum type) noexcept {
    return type == GL_INT || type == GL_INT_VEC2 || type == GL_INT_VEC3 || type == GL_INT_VEC4 ||
           type == GL_UNSIGNED_INT || type == GL_UNSIGNED_INT_VEC2 || type == GL_UNSIGNED_INT_VEC3 ||
           type == GL_UNSIGNED_INT_VEC4;
}

bool ReflectProgram(Impl& impl, GlPipelineEntry& pipeline, u32 program) noexcept {
    const GLuint glProgram = static_cast<GLuint>(program);
    pipeline.samplerUniformCount = 0;
    pipeline.blockCount = 0;
    pipeline.integerAttribMask = 0;
    GLint attribCount = 0;
    glGetProgramiv(glProgram, GL_ACTIVE_ATTRIBUTES, &attribCount);
    for (GLint i = 0; i < attribCount; ++i) {
        char name[128];
        GLsizei length = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveAttrib(glProgram, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length, &size, &type,
                          name);
        (void)size;
        if (!IsIntegerAttribType(type)) {
            continue;
        }
        const GLint location = glGetAttribLocation(glProgram, name);
        if (location >= 0 && location < 32) {
            pipeline.integerAttribMask |= (1u << static_cast<u32>(location));
        }
    }
    GLint uniformCount = 0;
    glGetProgramiv(glProgram, GL_ACTIVE_UNIFORMS, &uniformCount);
    for (GLint i = 0; i < uniformCount; ++i) {
        char name[128];
        GLsizei length = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(glProgram, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length, &size,
                           &type, name);
        (void)size;
        if (!IsSamplerType(type)) {
            continue;
        }
        const GLint location = glGetUniformLocation(glProgram, name);
        InsertSamplerUniform(pipeline, name, static_cast<i32>(location));
    }
    GLint blockCount = 0;
    glGetProgramiv(glProgram, GL_ACTIVE_UNIFORM_BLOCKS, &blockCount);
    for (GLint i = 0; i < blockCount; ++i) {
        char name[128];
        GLsizei length = 0;
        glGetActiveUniformBlockName(glProgram, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length,
                                    name);
        name[sizeof(name) - 1u] = '\0';
        (void)length;
        GLint dataSize = 0;
        glGetActiveUniformBlockiv(glProgram, static_cast<GLuint>(i), GL_UNIFORM_BLOCK_DATA_SIZE, &dataSize);
        InsertUniformBlock(pipeline, name, static_cast<u32>(i), static_cast<u32>(dataSize > 0 ? dataSize : 0));
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        SetDiagGlError(impl, "WebGL2 program reflection failed", error);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Device lifecycle
// ---------------------------------------------------------------------------

WebGL2Device::WebGL2Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                           const WebGL2ContextInfo& contextInfo, int contextHandle) noexcept
    : DeviceBase(allocator, caps, desc), m_impl(nullptr), m_contextInfo(contextInfo),
      m_contextHandle(contextHandle) {
    if (!IsInitialized()) {
        return;
    }
    void* memory = allocator.AllocateRaw(sizeof(Impl), alignof(Impl));
    if (memory == nullptr) {
        return;
    }
    m_impl = ::new (memory) Impl(allocator);
    m_impl->contextHandle = contextHandle;
    m_impl->enableValidation = desc.enableValidation;
    if (!InitializeGlRuntime(*this, *m_impl)) {
        m_impl->~Impl();
        (void)allocator.DeallocateRaw(memory, sizeof(Impl), alignof(Impl));
        m_impl = nullptr;
        return;
    }
    m_contextInfo.contextGeneration = 1;
    m_contextInfo.contextLost = false;
}

WebGL2Device::~WebGL2Device() {
    if (m_impl != nullptr) {
        if (m_impl->runtimeReady) {
            DestroyGlObjectsAndRuntime(*m_impl);
        }
        Impl* impl = m_impl;
        m_impl = nullptr;
        impl->~Impl();
        (void)m_allocator.DeallocateRaw(impl, sizeof(Impl), alignof(Impl));
    }
    if (m_contextHandle > 0) {
        emscripten_webgl_destroy_context(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_contextHandle));
        m_contextHandle = 0;
    }
}

bool WebGL2Device::IsPlatformSupported() noexcept { return true; }

Result<Unique<WebGL2Device>> WebGL2Device::Create(AllocatorContext allocator, const WebGL2DeviceDesc& desc,
                                                  String* outDiagnostic) noexcept {
    if (outDiagnostic != nullptr && allocator.IsValid() && !outDiagnostic->GetAllocator().IsValid()) {
        *outDiagnostic = String(allocator);
    }
    if (!allocator.IsValid()) {
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"), StringView("invalid allocator"), 0});
    }
    if (desc.canvasSelector.IsEmpty() || desc.canvasSelector.Size() >= 128u ||
        desc.canvasSelector.ContainsEmbeddedNul()) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(StringView("WebGL2 context unavailable: invalid canvas selector"));
        }
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"),
                      StringView("canvas selector must be nonempty, NUL-terminated and shorter than 128 bytes"), 0});
    }
    char selector[128];
    memcpy(selector, desc.canvasSelector.Data(), desc.canvasSelector.Size());
    selector[desc.canvasSelector.Size()] = '\0';

    EmscriptenWebGLContextAttributes attributes;
    emscripten_webgl_init_context_attributes(&attributes);
    attributes.majorVersion = 2;
    attributes.minorVersion = 0;
    attributes.alpha = desc.alpha ? EM_TRUE : EM_FALSE;
    attributes.depth = desc.depth ? EM_TRUE : EM_FALSE;
    attributes.stencil = desc.stencil ? EM_TRUE : EM_FALSE;
    attributes.antialias = desc.antialias ? EM_TRUE : EM_FALSE;
    attributes.preserveDrawingBuffer = desc.preserveDrawingBuffer ? EM_TRUE : EM_FALSE;
    attributes.powerPreference = desc.highPerformance ? EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE
                                                      : EM_WEBGL_POWER_PREFERENCE_DEFAULT;
    attributes.failIfMajorPerformanceCaveat = desc.failIfMajorPerformanceCaveat ? EM_TRUE : EM_FALSE;
    attributes.enableExtensionsByDefault = EM_TRUE;

    const EMSCRIPTEN_WEBGL_CONTEXT_HANDLE context = emscripten_webgl_create_context(selector, &attributes);
    if (context <= 0) {
        char message[256];
        snprintf(message, sizeof(message),
                 "WebGL2 context unavailable: context creation failed for canvas selector '%s'", selector);
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(StringView(message));
        }
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"), StringView("WebGL2 context unavailable"), 0});
    }
    if (emscripten_webgl_make_context_current(context) != EMSCRIPTEN_RESULT_SUCCESS) {
        emscripten_webgl_destroy_context(context);
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(StringView("WebGL2 context unavailable: make current failed"));
        }
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"), StringView("WebGL2 context unavailable"), 0});
    }

    WebGL2ContextInfo info;
    ProbeContext(static_cast<int>(context), info);
    if (!info.isWebGL2 || info.maxTextureSize <= 0 || info.max3DTextureSize <= 0 ||
        info.maxArrayTextureLayers <= 0 || info.maxTextureImageUnits <= 0 || info.maxColorAttachments <= 0 ||
        info.maxUniformBlockSize <= 0 || info.uniformBufferOffsetAlignment <= 0 || info.maxVertexAttribs <= 0) {
        emscripten_webgl_destroy_context(context);
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(
                    StringView("WebGL2 context unavailable: required GL limits were not probed"));
        }
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"),
                      StringView("WebGL2 context probe failed or not a WebGL2 context"), 0});
    }

    const DeviceCaps caps = BuildWebGL2Caps(info);
    DeviceDesc deviceDesc;
    deviceDesc.backend = BackendType::WebGL2;
    deviceDesc.enableValidation = desc.enableValidation;
    deviceDesc.uploadRingBytes = desc.uploadRingBytes == 0 ? kDefaultUploadRingBytes : desc.uploadRingBytes;
    deviceDesc.maxFramesInFlight = 3;
    DeviceRequirements requirements;
    requirements.backend = BackendType::WebGL2;
    const RequirementReport report = CheckDeviceRequirements(caps, requirements);
    if (!report.satisfied) {
        emscripten_webgl_destroy_context(context);
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"),
                      StringView("WebGL2 caps do not satisfy defaults"), 0});
    }
    void* memory = allocator.AllocateRaw(sizeof(WebGL2Device), alignof(WebGL2Device));
    if (memory == nullptr) {
        emscripten_webgl_destroy_context(context);
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("WebGL2Device memory allocation failed"), 0});
    }
    WebGL2Device* object = ::new (memory) WebGL2Device(allocator, caps, deviceDesc, info, static_cast<int>(context));
    if (!object->IsInitialized() || object->m_impl == nullptr) {
        object->~WebGL2Device();
        (void)allocator.DeallocateRaw(memory, sizeof(WebGL2Device), alignof(WebGL2Device));
        return Result<Unique<WebGL2Device>>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"),
                      StringView("WebGL2Device partial initialization failed; objects reclaimed"), 0});
    }
    Unique<WebGL2Device> unique(object, &DestroyWebGL2DeviceObject, nullptr);
    if (outDiagnostic != nullptr) {
        (void)outDiagnostic->TryAssignCString(StringView("WebGL2 context initialized"));
    }
    return Result<Unique<WebGL2Device>>::Success(static_cast<Unique<WebGL2Device>&&>(unique));
}

bool WebGL2Device::IsContextLost() const noexcept {
    if (m_impl == nullptr) {
        return false;
    }
    return m_impl->contextLost || m_impl->contextHandle <= 0 ||
           emscripten_is_webgl_context_lost(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_impl->contextHandle)) != 0;
}

StringView WebGL2Device::LastDiagnostic() const noexcept {
    return m_impl != nullptr ? m_impl->lastDiagnostic.View() : StringView();
}

u32 WebGL2Device::PollGlError() noexcept {
    if (m_impl == nullptr) {
        return 0;
    }
    const u32 drained = DrainGlError();
    const u32 accumulated = m_impl->lastGlError;
    m_impl->lastGlError = 0;
    return accumulated != 0 ? accumulated : drained;
}

u32 WebGL2Device::LastUnpackAlignment() const noexcept {
    return m_impl != nullptr ? m_impl->lastUnpackAlignment : 4u;
}

WebGL2StateCacheStats WebGL2Device::GetStateCacheStats() const noexcept {
    return m_impl != nullptr ? m_impl->state.stats : WebGL2StateCacheStats{};
}

WebGL2SyncStats WebGL2Device::GetSyncStats() const noexcept {
    return m_impl != nullptr ? m_impl->syncStats : WebGL2SyncStats{};
}

void WebGL2Device::InvalidateStateCache() noexcept {
    if (m_impl != nullptr) {
        ResetStateCache(*m_impl, true);
    }
}

void WebGL2Device::SimulateExternalGlStateMutationForTest() noexcept {
    if (m_impl == nullptr || m_impl->contextLost) {
        return;
    }
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    (void)DrainGlError();
}

void WebGL2Device::SimulateNextFenceTimeoutsForTest(u32 timeoutPolls) noexcept {
    if (m_impl != nullptr) {
        m_impl->forcedFenceTimeoutPolls = timeoutPolls;
    }
}

void WebGL2Device::SimulateNextFenceWaitFailureForTest() noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextFenceWait = true;
    }
}

void WebGL2Device::SimulateNextFenceCreateFailureForTest() noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextFenceCreate = true;
    }
}

void WebGL2Device::SimulateNextRestoreFailureForTest() noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextRestore = true;
    }
}

FormatCapabilities WebGL2Device::GetFormatCapabilities(Format format) const noexcept {
    FormatCapabilities caps;
    GlFormatMapping mapping;
    if (format == Format::Undefined || !MapGlFormat(format, mapping)) {
        caps.status = CapabilityStatus::Unavailable;
        return caps;
    }
    caps.status = CapabilityStatus::Supported;
    caps.sampled = mapping.components > 0;
    caps.linearFilter = caps.sampled;
    caps.renderAttachment = mapping.colorRenderable;
    caps.blendable = mapping.colorRenderable && !mapping.depth;
    caps.storage = false;
    caps.copySrc = true;
    caps.copyDst = true;
    caps.vertex = false;
    caps.msaaSampleMask = 0x01;
    return caps;
}

Result<BufferHandle> WebGL2Device::CreateBuffer(const BufferDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BufferHandle>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<BufferHandle>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    const bool isIndex = HasUsage(desc.usage, BufferUsage::Index);
    if (isIndex && HasUsage(desc.usage, BufferUsage::Vertex | BufferUsage::Uniform | BufferUsage::Storage |
                                       BufferUsage::Indirect | BufferUsage::AccelerationStructure)) {
        return Result<BufferHandle>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"),
                      StringView("WebGL2 requires a dedicated index buffer"), 0});
    }
    Result<BufferHandle> created = DeviceBase::CreateBuffer(desc);
    if (created.IsErr()) {
        return created;
    }
    const BufferHandle handle = created.Value();
    ErrorCode code = ErrorCode::Ok;
    const BufferRecord* record = m_buffers.Find(handle, code);
    if (record == nullptr) {
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                Error{code, StringView("RHI.WebGL2"), StringView("buffer record unavailable after creation"), 0});
    }
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    if (buffer == 0) {
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), StringView("glGenBuffers failed"), 0});
    }
    // WebGL fixes the buffer class on first bind. Preserve the active VAO's element binding.
    const GLenum target = isIndex ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
    GLint previousElement = 0;
    if (isIndex) {
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &previousElement);
    }
    glBindBuffer(target, buffer);
    const GLenum usage = (HasUsage(record->desc.usage, BufferUsage::CopyDst) ||
                          HasUsage(record->desc.usage, BufferUsage::MapWrite))
                                 ? static_cast<GLenum>(GL_DYNAMIC_DRAW)
                                 : static_cast<GLenum>(GL_STATIC_DRAW);
    glBufferData(target, static_cast<GLsizeiptr>(record->desc.size), nullptr, usage);
    if (isIndex) {
        glBindBuffer(target, static_cast<GLuint>(previousElement));
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        glDeleteBuffers(1, &buffer);
        (void)DeviceBase::DestroyBuffer(handle);
        SetDiagGlError(*m_impl, "WebGL2 buffer allocation failed", error);
        return Result<BufferHandle>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.WebGL2"),
                                                   m_impl->lastDiagnostic.View(), 0});
    }
    GlBufferEntry entry;
    entry.handleRaw = handle.value;
    entry.glBuffer = static_cast<u32>(buffer);
    entry.size = record->desc.size;
    if (!PushBack(m_impl->buffers, entry)) {
        glDeleteBuffers(1, &buffer);
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("buffer tracking allocation failed"), 0});
    }
    return created;
}

Result<TextureHandle> WebGL2Device::CreateTexture(const TextureDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<TextureHandle>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<TextureHandle>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    GlFormatMapping mapping;
    if (!MapGlFormat(desc.format, mapping)) {
        SetDiag(*m_impl, "texture format is unavailable in the WebGL2 backend");
        return Result<TextureHandle>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"),
                                                   m_impl->lastDiagnostic.View(), 0});
    }
    if (desc.dimension == TextureDimension::Dim1D) {
        return Result<TextureHandle>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"), StringView("WebGL2 has no 1D textures"), 0});
    }
    if (desc.sampleCount != 1) {
        return Result<TextureHandle>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"),
                      StringView("WebGL2 texture objects support sampleCount=1 only"), 0});
    }
    Result<TextureHandle> created = DeviceBase::CreateTexture(desc);
    if (created.IsErr()) {
        return created;
    }
    const TextureHandle handle = created.Value();
    ErrorCode code = ErrorCode::Ok;
    const TextureRecord* record = m_textures.Find(handle, code);
    if (record == nullptr) {
        (void)DeviceBase::DestroyTexture(handle);
        return Result<TextureHandle>::Failure(
                Error{code, StringView("RHI.WebGL2"), StringView("texture record unavailable after creation"), 0});
    }
    const NormalizedTextureDesc& normalized = record->desc;
    const GLenum target = normalized.dimension == TextureDimension::Dim3D
                                  ? static_cast<GLenum>(GL_TEXTURE_3D)
                                  : (normalized.arrayLayers > 1u ? static_cast<GLenum>(GL_TEXTURE_2D_ARRAY)
                                                                 : static_cast<GLenum>(GL_TEXTURE_2D));
    GLuint texture = 0;
    glGenTextures(1, &texture);
    if (texture == 0) {
        (void)DeviceBase::DestroyTexture(handle);
        return Result<TextureHandle>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), StringView("glGenTextures failed"), 0});
    }
    glBindTexture(target, texture);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    for (u32 level = 0; level < normalized.mipLevels; ++level) {
        Extent3D mipExtent;
        if (ComputeMipExtent(normalized, level, mipExtent).IsErr()) {
            glDeleteTextures(1, &texture);
            (void)DeviceBase::DestroyTexture(handle);
            return Result<TextureHandle>::Failure(
                    Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"), StringView("invalid mip extent"), 0});
        }
        if (target == GL_TEXTURE_2D) {
            glTexImage2D(target, static_cast<GLint>(level), static_cast<GLint>(mapping.internalFormat),
                         static_cast<GLsizei>(mipExtent.width), static_cast<GLsizei>(mipExtent.height), 0,
                         static_cast<GLenum>(mapping.format), static_cast<GLenum>(mapping.type), nullptr);
        } else if (target == GL_TEXTURE_2D_ARRAY) {
            glTexImage3D(target, static_cast<GLint>(level), static_cast<GLint>(mapping.internalFormat),
                         static_cast<GLsizei>(mipExtent.width), static_cast<GLsizei>(mipExtent.height),
                         static_cast<GLsizei>(normalized.arrayLayers), 0, static_cast<GLenum>(mapping.format),
                         static_cast<GLenum>(mapping.type), nullptr);
        } else {
            glTexImage3D(target, static_cast<GLint>(level), static_cast<GLint>(mapping.internalFormat),
                         static_cast<GLsizei>(mipExtent.width), static_cast<GLsizei>(mipExtent.height),
                         static_cast<GLsizei>(mipExtent.depth), 0, static_cast<GLenum>(mapping.format),
                         static_cast<GLenum>(mapping.type), nullptr);
        }
        const u32 error = DrainGlError();
        if (error != 0) {
            glDeleteTextures(1, &texture);
            (void)DeviceBase::DestroyTexture(handle);
            SetDiagGlError(*m_impl, "WebGL2 texture allocation failed", error);
            return Result<TextureHandle>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.WebGL2"),
                                                       m_impl->lastDiagnostic.View(), 0});
        }
    }
    GlTextureEntry entry;
    entry.handleRaw = handle.value;
    entry.glTexture = static_cast<u32>(texture);
    entry.glTarget = static_cast<u32>(target);
    entry.glInternalFormat = mapping.internalFormat;
    entry.glFormat = mapping.format;
    entry.glType = mapping.type;
    entry.width = normalized.extent.width;
    entry.height = normalized.extent.height;
    entry.depth = normalized.extent.depth;
    entry.arrayLayers = normalized.arrayLayers;
    entry.mipLevels = normalized.mipLevels;
    entry.bytesPerPixel = mapping.bytesPerPixel;
    entry.rhiFormat = normalized.format;
    entry.isDepth = mapping.depth;
    entry.isStencil = mapping.stencil;
    entry.colorRenderable = mapping.colorRenderable && !mapping.depth;
    if (!PushBack(m_impl->textures, entry)) {
        glDeleteTextures(1, &texture);
        (void)DeviceBase::DestroyTexture(handle);
        return Result<TextureHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("texture tracking allocation failed"), 0});
    }
    return created;
}

Result<SamplerHandle> WebGL2Device::CreateSampler(const SamplerDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SamplerHandle>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<SamplerHandle>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Result<SamplerHandle> created = DeviceBase::CreateSampler(desc);
    if (created.IsErr()) {
        return created;
    }
    const SamplerHandle handle = created.Value();
    if (FindByRaw(m_impl->samplers, handle.value) != nullptr) {
        return created;
    }
    ErrorCode code = ErrorCode::Ok;
    const SamplerRecord* record = m_samplers.Find(handle, code);
    if (record == nullptr) {
        return Result<SamplerHandle>::Failure(
                Error{code, StringView("RHI.WebGL2"), StringView("sampler record unavailable after creation"), 0});
    }
    GLuint sampler = 0;
    glGenSamplers(1, &sampler);
    if (sampler == 0) {
        (void)DeviceBase::DestroySampler(handle);
        return Result<SamplerHandle>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), StringView("glGenSamplers failed"), 0});
    }
    glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(MapFilterToGlImpl(record->desc.magFilter)));
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER,
                        static_cast<GLint>(MapMinFilterToGlImpl(record->desc.minFilter, record->desc.mipmapFilter)));
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, static_cast<GLint>(MapAddressToGlImpl(record->desc.addressU)));
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, static_cast<GLint>(MapAddressToGlImpl(record->desc.addressV)));
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_R, static_cast<GLint>(MapAddressToGlImpl(record->desc.addressW)));
    if (record->desc.compareEnabled) {
        glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, static_cast<GLint>(GL_COMPARE_REF_TO_TEXTURE));
        glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_FUNC, static_cast<GLint>(MapCompareToGlImpl(record->desc.compare)));
    } else {
        glSamplerParameteri(sampler, GL_TEXTURE_COMPARE_MODE, static_cast<GLint>(GL_NONE));
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        glDeleteSamplers(1, &sampler);
        (void)DeviceBase::DestroySampler(handle);
        SetDiagGlError(*m_impl, "WebGL2 sampler creation failed", error);
        return Result<SamplerHandle>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                                   m_impl->lastDiagnostic.View(), 0});
    }
    GlSamplerEntry entry;
    entry.handleRaw = handle.value;
    entry.glSampler = static_cast<u32>(sampler);
    if (!PushBack(m_impl->samplers, entry)) {
        glDeleteSamplers(1, &sampler);
        (void)DeviceBase::DestroySampler(handle);
        return Result<SamplerHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("sampler tracking allocation failed"), 0});
    }
    return created;
}

Result<ShaderModuleHandle> WebGL2Device::CreateShaderModule(const ShaderModuleDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<ShaderModuleHandle>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<ShaderModuleHandle>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    if (desc.stage == ShaderStage::Compute) {
        return Result<ShaderModuleHandle>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"), StringView("WebGL2 compute shaders unavailable"), 0});
    }
    Result<ShaderModuleHandle> created = DeviceBase::CreateShaderModule(desc);
    if (created.IsErr()) {
        return created;
    }
    const ShaderModuleHandle handle = created.Value();
    ErrorCode code = ErrorCode::Ok;
    const ShaderRecord* record = m_shaders.Find(handle, code);
    if (record == nullptr) {
        (void)DeviceBase::DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(
                Error{code, StringView("RHI.WebGL2"), StringView("shader record unavailable after creation"), 0});
    }
    u32 glShader = 0;
    if (!CompileGlShader(glShader, record->desc.source.View(), desc.stage, *m_impl)) {
        const u32 position = FindFirstGlslLine(m_impl->lastDiagnostic.View().Data() == nullptr
                                                      ? ""
                                                      : m_impl->lastDiagnostic.View().Data());
        (void)DeviceBase::DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(Error{ErrorCode::CompileFailed, StringView("RHI.WebGL2"),
                                                         m_impl->lastDiagnostic.View(), position});
    }
    GlShaderEntry entry;
    entry.handleRaw = handle.value;
    entry.glShader = glShader;
    entry.stage = desc.stage;
    if (!PushBack(m_impl->shaders, entry)) {
        glDeleteShader(static_cast<GLuint>(glShader));
        (void)DeviceBase::DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("shader tracking allocation failed"), 0});
    }
    return created;
}

Result<RenderPipelineHandle> WebGL2Device::CreateRenderPipeline(const RenderPipelineDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Result<RenderPipelineHandle> created = DeviceBase::CreateRenderPipeline(desc);
    if (created.IsErr()) {
        return created;
    }
    const RenderPipelineHandle handle = created.Value();
    GlShaderEntry* vs = FindByRaw(m_impl->shaders, desc.vertexShader.value);
    GlShaderEntry* fs = FindByRaw(m_impl->shaders, desc.fragmentShader.value);
    if (vs == nullptr || fs == nullptr) {
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("shader module was not compiled"), 0});
    }
    ErrorCode code = ErrorCode::Ok;
    const ShaderRecord* vsRecord = m_shaders.Find(desc.vertexShader, code);
    const ShaderRecord* fsRecord = m_shaders.Find(desc.fragmentShader, code);
    if (vsRecord == nullptr || fsRecord == nullptr) {
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.WebGL2"), StringView("shader record missing"), 0});
    }
    u32 program = 0;
    if (!LinkGlProgram(program, vs->glShader, fs->glShader, *m_impl, vsRecord->desc.source.View(),
                       fsRecord->desc.source.View())) {
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(Error{ErrorCode::CompileFailed, StringView("RHI.WebGL2"),
                                                           m_impl->lastDiagnostic.View(), 0});
    }
    GlPipelineEntry entry;
    entry.handleRaw = handle.value;
    entry.glProgram = program;
    entry.topology = MapTopologyToGlImpl(desc.primitive.topology);
    entry.cullMode = static_cast<u8>(desc.primitive.cullMode);
    entry.frontFace = static_cast<u8>(desc.primitive.frontFace);
    entry.depthFormat = desc.depthStencil.format;
    entry.depthWriteEnabled = desc.depthStencil.depthWriteEnabled;
    entry.depthCompare = desc.depthStencil.depthCompare;
    if (desc.colorTargets.Size() > 0) {
        const ColorTargetState& target = desc.colorTargets[0];
        entry.blend = target.blend;
        entry.writeMask = target.writeMask;
    } else {
        entry.writeMask = 0x0F;
    }
    if (!ReflectProgram(*m_impl, entry, program)) {
        glDeleteProgram(static_cast<GLuint>(program));
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                                           m_impl->lastDiagnostic.View(), 0});
    }
    // Assign uniform block binding points in pipeline-layout order; active blocks
    // are sorted by name and paired deterministically with UniformBuffer entries.
    ErrorCode layoutCode = ErrorCode::Ok;
    const RenderPipelineRecord* pipelineRecord = m_pipelines.Find(handle, layoutCode);
    if (pipelineRecord != nullptr) {
        const PipelineLayoutRecord* layoutRecord = m_pipelineLayouts.Find(pipelineRecord->info.layout, layoutCode);
        u32 uboCount = 0;
        if (layoutRecord != nullptr) {
            for (size_t i = 0; i < layoutRecord->layouts.Size(); ++i) {
                const BindGroupLayoutHandle layoutHandle = *layoutRecord->layouts.TryGet(i);
                const BindGroupLayoutRecord* bgLayout = m_bindGroupLayouts.Find(layoutHandle, layoutCode);
                if (bgLayout == nullptr) {
                    continue;
                }
                for (size_t e = 0; e < bgLayout->desc.entries.Size(); ++e) {
                    const BindingLayoutEntry* bindingEntry = bgLayout->desc.entries.TryGet(e);
                    if (bindingEntry != nullptr && bindingEntry->type == BindingType::UniformBuffer) {
                        ++uboCount;
                    }
                }
            }
        }
        if (entry.blockCount > uboCount ||
            entry.blockCount > static_cast<u32>(m_contextInfo.maxUniformBufferBindings)) {
            glDeleteProgram(static_cast<GLuint>(program));
            (void)DeviceBase::DestroyRenderPipeline(handle);
            SetDiag(*m_impl, "pipeline active uniform blocks exceed layout UniformBuffer bindings");
            return Result<RenderPipelineHandle>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.WebGL2"),
                                                               m_impl->lastDiagnostic.View(), 0});
        }
        for (u32 i = 0; i < entry.blockCount; ++i) {
            entry.blocks[i].glBindingPoint = i;
        }
    }
    if (!PushBack(m_impl->pipelines, entry)) {
        glDeleteProgram(static_cast<GLuint>(program));
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("pipeline tracking allocation failed"), 0});
    }
    return created;
}

Result<SwapchainHandle> WebGL2Device::CreateSwapchain(const SwapchainDesc& desc) {
    (void)desc;
    return Result<SwapchainHandle>::Failure(
            Error{ErrorCode::UnsupportedPlatform, StringView("RHI.WebGL2"),
                  StringView("WebGL2 backend renders to the canvas default framebuffer; swapchain objects are unsupported"), 0});
}

Result<void> WebGL2Device::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) {
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    Result<void> baseResult = DeviceBase::WriteBuffer(buffer, offset, data);
    if (baseResult.IsErr()) {
        return baseResult;
    }
    if (data.Size() == 0) {
        return Result<void>::Success();
    }
    GlBufferEntry* entry = FindByRaw(m_impl->buffers, buffer.value);
    if (entry == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.WebGL2"), StringView("WebGL2 buffer mapping missing"), 0});
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, static_cast<GLuint>(entry->glBuffer));
    glBufferSubData(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.Size()),
                    data.Data());
    if (m_impl->enableValidation) {
        const u32 error = DrainGlError();
        if (error != 0) {
            if (m_impl->lastGlError == 0) {
                m_impl->lastGlError = error;
            }
            if (error == kGlContextLostWebgl || error == kGlContextLostKhr || IsContextLost()) {
                m_impl->contextLost = true;
                m_contextInfo.contextLost = true;
                MarkDeviceLost(ErrorCode::DeviceLost);
                SetDiagGlError(*m_impl, "WebGL2 context lost during buffer sub-upload", error);
                return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                                   m_impl->lastDiagnostic.View(), 0});
            }
            SetDiagGlError(*m_impl, "WebGL2 buffer sub-upload failed", error);
            return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                               m_impl->lastDiagnostic.View(), 0});
        }
    }
    return Result<void>::Success();
}

void WebGL2Device::OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept {
    (void)backendId;
    if (m_impl == nullptr || m_impl->contextLost) {
        return;
    }
    if (kind == ResourceKind::Buffer) {
        GlBufferEntry* entry = FindByRaw(m_impl->buffers, handleRaw);
        if (entry != nullptr) {
            if (entry->glBuffer != 0) {
                GLuint id = entry->glBuffer;
                glDeleteBuffers(1, &id);
            }
            const size_t index = static_cast<size_t>(entry - m_impl->buffers.Data());
            EraseAt(m_impl->buffers, index);
        }
    } else if (kind == ResourceKind::Texture) {
        GlTextureEntry* entry = FindByRaw(m_impl->textures, handleRaw);
        if (entry != nullptr) {
            if (entry->glTexture != 0) {
                GLuint id = entry->glTexture;
                glDeleteTextures(1, &id);
            }
            const size_t index = static_cast<size_t>(entry - m_impl->textures.Data());
            EraseAt(m_impl->textures, index);
        }
    } else if (kind == ResourceKind::TextureView) {
        for (size_t i = m_impl->fbos.Size(); i > 0; --i) {
            GlFboEntry* entry = m_impl->fbos.TryGet(i - 1u);
            if (entry == nullptr) {
                continue;
            }
            bool referencesView = entry->key.depthView == handleRaw;
            for (u32 c = 0; c < entry->key.colorCount; ++c) {
                if (entry->key.colorViews[c] == handleRaw) {
                    referencesView = true;
                }
            }
            if (referencesView) {
                if (entry->glFbo != 0) {
                    if (m_impl->boundFbo == entry->glFbo) {
                        glBindFramebuffer(GL_FRAMEBUFFER, 0);
                        m_impl->boundFbo = 0;
                    }
                    GLuint id = entry->glFbo;
                    glDeleteFramebuffers(1, &id);
                }
                EraseAt(m_impl->fbos, i - 1u);
            }
        }
    } else if (kind == ResourceKind::Sampler) {
        GlSamplerEntry* entry = FindByRaw(m_impl->samplers, handleRaw);
        if (entry != nullptr) {
            if (entry->glSampler != 0) {
                GLuint id = entry->glSampler;
                glDeleteSamplers(1, &id);
            }
            const size_t index = static_cast<size_t>(entry - m_impl->samplers.Data());
            EraseAt(m_impl->samplers, index);
        }
    } else if (kind == ResourceKind::ShaderModule) {
        GlShaderEntry* entry = FindByRaw(m_impl->shaders, handleRaw);
        if (entry != nullptr) {
            if (entry->glShader != 0) {
                glDeleteShader(static_cast<GLuint>(entry->glShader));
            }
            const size_t index = static_cast<size_t>(entry - m_impl->shaders.Data());
            EraseAt(m_impl->shaders, index);
        }
    } else if (kind == ResourceKind::RenderPipeline) {
        GlPipelineEntry* entry = FindByRaw(m_impl->pipelines, handleRaw);
        if (entry != nullptr) {
            if (entry->glProgram != 0) {
                if (m_impl->state.knownProgram && m_impl->state.program == entry->glProgram) {
                    glUseProgram(0);
                    m_impl->state.knownProgram = false;
                    m_impl->state.program = 0;
                }
                glDeleteProgram(static_cast<GLuint>(entry->glProgram));
            }
            const size_t index = static_cast<size_t>(entry - m_impl->pipelines.Data());
            EraseAt(m_impl->pipelines, index);
        }
    }
    if (m_impl->enableValidation) {
        (void)DrainGlError();
    }
}

Result<void> WebGL2Device::RecompilePipeline(RenderPipelineHandle pipeline, StringView vertexSource,
                                            StringView fragmentSource) noexcept {
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 runtime is not initialized"), 0});
    }
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    GlPipelineEntry* existing = FindByRaw(m_impl->pipelines, pipeline.value);
    if (existing == nullptr) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.WebGL2"), StringView("pipeline handle is stale or invalid"), 0});
    }
    u32 newVertex = 0;
    if (!CompileGlShader(newVertex, vertexSource, ShaderStage::Vertex, *m_impl)) {
        return Result<void>::Failure(Error{ErrorCode::CompileFailed, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    u32 newFragment = 0;
    if (!CompileGlShader(newFragment, fragmentSource, ShaderStage::Fragment, *m_impl)) {
        glDeleteShader(static_cast<GLuint>(newVertex));
        (void)DrainGlError();
        return Result<void>::Failure(Error{ErrorCode::CompileFailed, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    u32 newProgram = 0;
    const bool linked = LinkGlProgram(newProgram, newVertex, newFragment, *m_impl, vertexSource, fragmentSource);
    glDeleteShader(static_cast<GLuint>(newVertex));
    glDeleteShader(static_cast<GLuint>(newFragment));
    (void)DrainGlError();
    if (!linked) {
        return Result<void>::Failure(Error{ErrorCode::CompileFailed, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    GlPipelineEntry candidate = *existing;
    const u32 oldProgram = candidate.glProgram;
    candidate.glProgram = newProgram;
    if (!ReflectProgram(*m_impl, candidate, newProgram)) {
        glDeleteProgram(static_cast<GLuint>(newProgram));
        (void)DrainGlError();
        return Result<void>::Failure(Error{ErrorCode::CompileFailed, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    for (u32 i = 0; i < candidate.blockCount; ++i) {
        candidate.blocks[i].glBindingPoint = i;
    }
    // Swap only after full candidate success so a failed recompile/link never
    // corrupts the active/cached program.
    *existing = candidate;
    if (m_impl->state.knownProgram && m_impl->state.program == oldProgram) {
        m_impl->state.knownProgram = false;
        m_impl->state.program = 0;
    }
    glDeleteProgram(static_cast<GLuint>(oldProgram));
    (void)DrainGlError();
    return Result<void>::Success();
}

Result<void> WebGL2Device::TriggerContextLossForTest() noexcept {
    if (m_impl == nullptr || m_impl->contextLost) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("WebGL2 context is already lost or unavailable"), 0});
    }
    EM_ASM({
        var canvas = document.getElementById('nova-webgl2-fixture');
        if (!canvas) {
            canvas = document.querySelector('canvas');
        }
        var gl = canvas ? canvas.getContext('webgl2') : null;
        var ext = gl ? gl.getExtension('WEBGL_lose_context') : null;
        window.__novaLoseExt = ext;
        if (ext) {
            ext.loseContext();
        }
    });
    if (!emscripten_is_webgl_context_lost(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_contextHandle))) {
        SetDiag(*m_impl, "WEBGL_lose_context loseContext() did not lose the context");
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    m_impl->contextLost = true;
    m_contextInfo.contextLost = true;
    ClearGlMapsWithoutDelete(*m_impl);

    const u32 newEpoch = AllocateNextDeviceEpoch();
    if (newEpoch == 0u) {
        MarkDeviceLost(ErrorCode::OutOfCapacity);
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.WebGL2"), StringView("device epoch counter exhausted"), 0});
    }
    m_epoch = newEpoch;
    ResetPartialExecutionTracking();
    const size_t ringCapacity = m_uploadRing.CapacityBytes();
    m_uploadRing.Release();
    m_deferred.Reset();
    m_lastSubmittedValue = 0;
    m_completedValue = 0;
    m_lastSubmittedToken = SubmissionToken{};
    m_buffers = ResourceTable<BufferTag, BufferRecord>();
    m_textures = ResourceTable<TextureTag, TextureRecord>();
    m_textureViews = ResourceTable<TextureViewTag, TextureViewRecord>();
    m_samplers = ResourceTable<SamplerTag, SamplerRecord>();
    m_shaders = ResourceTable<ShaderModuleTag, ShaderRecord>();
    m_bindGroupLayouts = ResourceTable<BindGroupLayoutTag, BindGroupLayoutRecord>();
    m_bindGroups = ResourceTable<BindGroupTag, BindGroupRecord>();
    m_pipelineLayouts = ResourceTable<PipelineLayoutTag, PipelineLayoutRecord>();
    m_pipelines = ResourceTable<RenderPipelineTag, RenderPipelineRecord>();
    m_fences = ResourceTable<FenceTag, FenceRecord>();
    m_swapchains = ResourceTable<SwapchainTag, SwapchainRecord>();
    const bool initialized =
            m_buffers.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_textures.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_textureViews.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_samplers.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_shaders.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_bindGroupLayouts.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_bindGroups.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_pipelineLayouts.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_pipelines.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_fences.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_swapchains.Initialize(m_allocator, 128, m_epoch).IsOk() &&
            m_uploadRing.Initialize(m_allocator, ringCapacity == 0 ? kDefaultUploadRingBytes : ringCapacity,
                                    m_epoch)
                    .IsOk() &&
            m_deferred.Initialize(m_allocator, 256).IsOk();
    if (!initialized) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.WebGL2"), StringView("failed to reset device tables for new context epoch"), 0});
    }
    MarkDeviceLost(ErrorCode::DeviceLost);
    return Result<void>::Success();
}

Result<void> WebGL2Device::FinishContextRestoreForTest() noexcept {
    if (m_impl == nullptr || !m_impl->contextLost) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.WebGL2"), StringView("no WebGL2 context loss is pending"), 0});
    }
    if (emscripten_is_webgl_context_lost(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_contextHandle))) {
        SetDiag(*m_impl, "WebGL2 context is still lost; wait for webglcontextrestored");
        return Result<void>::Failure(Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    if (emscripten_webgl_make_context_current(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_contextHandle)) !=
        EMSCRIPTEN_RESULT_SUCCESS) {
        return Result<void>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.WebGL2"), StringView("could not make restored WebGL2 context current"), 0});
    }
    if (m_impl->failNextRestore) {
        m_impl->failNextRestore = false;
        SetDiag(*m_impl, "injected WebGL2 restore failure; device remains lost and retryable");
        return Result<void>::Failure(
                Error{ErrorCode::InternalError, StringView("RHI.WebGL2"), m_impl->lastDiagnostic.View(), 0});
    }
    if (!InitializeGlRuntime(*this, *m_impl)) {
        return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("RHI.WebGL2"),
                                           m_impl->lastDiagnostic.View(), 0});
    }
    const u32 generation = m_contextInfo.contextGeneration;
    WebGL2ContextInfo refreshed;
    ProbeContext(m_contextHandle, refreshed);
    refreshed.contextGeneration = generation + 1u;
    refreshed.contextLost = false;
    m_contextInfo = refreshed;
    m_impl->contextLost = false;
    m_lost = false;
    m_lostReason = ErrorCode::Ok;
    return Result<void>::Success();
}

#else

// ---------------------------------------------------------------------------
// Native host: clean unavailable stubs (header compiles and links on g++).
// ---------------------------------------------------------------------------

WebGL2Device::WebGL2Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                           const WebGL2ContextInfo& contextInfo, int contextHandle) noexcept
    : DeviceBase(allocator, caps, desc), m_impl(nullptr), m_contextInfo(contextInfo),
      m_contextHandle(contextHandle) {}

WebGL2Device::~WebGL2Device() = default;

bool WebGL2Device::IsPlatformSupported() noexcept { return false; }

Result<Unique<WebGL2Device>> WebGL2Device::Create(AllocatorContext allocator, const WebGL2DeviceDesc& desc,
                                                  String* outDiagnostic) noexcept {
    (void)desc;
    if (outDiagnostic != nullptr && allocator.IsValid() && !outDiagnostic->GetAllocator().IsValid()) {
        *outDiagnostic = String(allocator);
    }
    if (outDiagnostic != nullptr && outDiagnostic->GetAllocator().IsValid()) {
        (void)outDiagnostic->TryAssignCString(NativeUnavailableMessage());
    }
    return NativeUnavailableResult<Unique<WebGL2Device>>();
}

bool WebGL2Device::IsContextLost() const noexcept { return false; }
StringView WebGL2Device::LastDiagnostic() const noexcept { return NativeUnavailableMessage(); }
u32 WebGL2Device::PollGlError() noexcept { return 0; }
u32 WebGL2Device::LastUnpackAlignment() const noexcept { return 4; }
WebGL2StateCacheStats WebGL2Device::GetStateCacheStats() const noexcept { return WebGL2StateCacheStats{}; }
WebGL2SyncStats WebGL2Device::GetSyncStats() const noexcept { return WebGL2SyncStats{}; }
void WebGL2Device::InvalidateStateCache() noexcept {}
void WebGL2Device::SimulateExternalGlStateMutationForTest() noexcept {}
void WebGL2Device::SimulateNextFenceTimeoutsForTest(u32) noexcept {}
void WebGL2Device::SimulateNextFenceWaitFailureForTest() noexcept {}
void WebGL2Device::SimulateNextFenceCreateFailureForTest() noexcept {}
void WebGL2Device::SimulateNextRestoreFailureForTest() noexcept {}
Result<void> WebGL2Device::ReadBufferRange(BufferHandle, u64, u64, Span<u8>) noexcept { return NativeUnavailable(); }
Result<void> WebGL2Device::WriteTexturePixels(const WebGL2TextureUpload&, Span<const u8>) noexcept {
    return NativeUnavailable();
}
Result<void> WebGL2Device::ReadTextureRGBA8TopLeft(TextureHandle, u32, Span<u8>) noexcept {
    return NativeUnavailable();
}
Result<void> WebGL2Device::ClearDefaultFramebuffer(const ColorF&, float) noexcept { return NativeUnavailable(); }
Result<void> WebGL2Device::ReadDefaultFramebufferRGBA8TopLeft(Span<u8>) noexcept { return NativeUnavailable(); }
Result<void> WebGL2Device::ValidateFramebufferAttachments(const WebGL2FramebufferDesc&) const noexcept {
    return NativeUnavailable();
}
Result<WebGL2UniformBlockReport> WebGL2Device::ReflectUniformBlock(RenderPipelineHandle, StringView) const noexcept {
    return NativeUnavailableResult<WebGL2UniformBlockReport>();
}
Result<void> WebGL2Device::ValidateUniformBlockLayout(RenderPipelineHandle, StringView,
                                                      Span<const WebGL2UniformFieldDesc>, u32, u32) const noexcept {
    return NativeUnavailable();
}
Result<void> WebGL2Device::RecompilePipeline(RenderPipelineHandle, StringView, StringView) {
    return NativeUnavailable();
}
Result<void> WebGL2Device::TriggerContextLossForTest() { return NativeUnavailable(); }
Result<void> WebGL2Device::FinishContextRestoreForTest() { return NativeUnavailable(); }
Result<void> WebGL2Device::ValidateCommandBuffer(const CommandBuffer&) const noexcept { return NativeUnavailable(); }
Result<void> WebGL2Device::ExecuteCommandBuffer(const CommandBuffer&, bool&, u32&) noexcept {
    return NativeUnavailable();
}
Result<BufferHandle> WebGL2Device::CreateBuffer(const BufferDesc&) { return NativeUnavailableResult<BufferHandle>(); }
Result<TextureHandle> WebGL2Device::CreateTexture(const TextureDesc&) {
    return NativeUnavailableResult<TextureHandle>();
}
Result<SamplerHandle> WebGL2Device::CreateSampler(const SamplerDesc&) {
    return NativeUnavailableResult<SamplerHandle>();
}
Result<ShaderModuleHandle> WebGL2Device::CreateShaderModule(const ShaderModuleDesc&) {
    return NativeUnavailableResult<ShaderModuleHandle>();
}
Result<RenderPipelineHandle> WebGL2Device::CreateRenderPipeline(const RenderPipelineDesc&) {
    return NativeUnavailableResult<RenderPipelineHandle>();
}
Result<SwapchainHandle> WebGL2Device::CreateSwapchain(const SwapchainDesc&) {
    return NativeUnavailableResult<SwapchainHandle>();
}
Result<void> WebGL2Device::WriteBuffer(BufferHandle, u64, Span<const u8>) { return NativeUnavailable(); }
Result<SubmissionToken> WebGL2Device::Submit(const CommandBuffer&) {
    return NativeUnavailableResult<SubmissionToken>();
}
Result<void> WebGL2Device::WaitIdle() { return NativeUnavailable(); }
void WebGL2Device::Poll() noexcept {}
FormatCapabilities WebGL2Device::GetFormatCapabilities(Format format) const noexcept {
    FormatCapabilities caps;
    caps.status = CapabilityStatus::Unavailable;
    (void)format;
    return caps;
}
void WebGL2Device::OnBackendDestroy(ResourceKind, u64, u64) noexcept {}

#endif

} // namespace nova::rhi::webgl2
