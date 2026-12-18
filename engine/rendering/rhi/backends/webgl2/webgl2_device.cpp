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

NOVA_WEBGL2_NOINLINE void ProbeContext(int contextHandle, WebGL2ContextInfo& info) noexcept {
    CopyGlString(info.vendor, GL_VENDOR);
    CopyGlString(info.renderer, GL_RENDERER);
    CopyGlString(info.version, GL_VERSION);
    CopyGlString(info.shadingLanguageVersion, GL_SHADING_LANGUAGE_VERSION);
    info.isWebGL2 = ContainsAscii(info.version, "WebGL 2") || ContainsAscii(info.version, "OpenGL ES 3");
    info.contextLost = emscripten_is_webgl_context_lost(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(contextHandle)) != 0;
    RefreshDrawingBufferSize(contextHandle, info);

    static constexpr struct {
        GLenum pname;
        i32 WebGL2ContextInfo::*field;
    } kIntParams[] = {
            {GL_MAX_TEXTURE_SIZE, &WebGL2ContextInfo::maxTextureSize},
            {GL_MAX_CUBE_MAP_TEXTURE_SIZE, &WebGL2ContextInfo::maxCubeMapTextureSize},
            {GL_MAX_3D_TEXTURE_SIZE, &WebGL2ContextInfo::max3DTextureSize},
            {GL_MAX_ARRAY_TEXTURE_LAYERS, &WebGL2ContextInfo::maxArrayTextureLayers},
            {GL_MAX_TEXTURE_IMAGE_UNITS, &WebGL2ContextInfo::maxTextureImageUnits},
            {GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &WebGL2ContextInfo::maxVertexTextureImageUnits},
            {GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &WebGL2ContextInfo::maxCombinedTextureImageUnits},
            {GL_MAX_COLOR_ATTACHMENTS, &WebGL2ContextInfo::maxColorAttachments},
            {GL_MAX_DRAW_BUFFERS, &WebGL2ContextInfo::maxDrawBuffers},
            {GL_MAX_VERTEX_ATTRIBS, &WebGL2ContextInfo::maxVertexAttribs},
            {GL_MAX_UNIFORM_BLOCK_SIZE, &WebGL2ContextInfo::maxUniformBlockSize},
            {GL_MAX_UNIFORM_BUFFER_BINDINGS, &WebGL2ContextInfo::maxUniformBufferBindings},
            {GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &WebGL2ContextInfo::uniformBufferOffsetAlignment},
            {GL_MAX_RENDERBUFFER_SIZE, &WebGL2ContextInfo::maxRenderbufferSize},
            {GL_MAX_SAMPLES, &WebGL2ContextInfo::maxSamples},
            {GL_MAX_VARYING_VECTORS, &WebGL2ContextInfo::maxVaryingVectors},
            {GL_MAX_VERTEX_UNIFORM_VECTORS, &WebGL2ContextInfo::maxVertexUniformVectors},
            {GL_MAX_FRAGMENT_UNIFORM_VECTORS, &WebGL2ContextInfo::maxFragmentUniformVectors},
            {GL_MAX_ELEMENTS_INDICES, &WebGL2ContextInfo::maxElementIndices},
            {GL_MAX_ELEMENTS_VERTICES, &WebGL2ContextInfo::maxElementVertices},
    };
    for (size_t i = 0; i < sizeof(kIntParams) / sizeof(kIntParams[0]); ++i) {
        GLint value = 0;
        glGetIntegerv(kIntParams[i].pname, &value);
        info.*(kIntParams[i].field) = static_cast<i32>(value);
    }
    GLint64 maxElementIndex = 0;
    glGetInteger64v(GL_MAX_ELEMENT_INDEX, &maxElementIndex);
    info.maxElementIndex = maxElementIndex > 0 ? static_cast<u64>(maxElementIndex) : 0u;

    const EMSCRIPTEN_WEBGL_CONTEXT_HANDLE handle = static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(contextHandle);
    info.hasFloatLinear = emscripten_webgl_enable_extension(handle, "OES_texture_float_linear") != 0;
    info.hasParallelShaderCompile = emscripten_webgl_enable_extension(handle, "KHR_parallel_shader_compile") != 0;
    (void)DrainGlError();
}

NOVA_WEBGL2_NOINLINE DeviceCaps BuildWebGL2Caps(const WebGL2ContextInfo& info) noexcept {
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
    limits.maxBufferSize = info.maxElementIndex > 0
                                   ? (info.maxElementIndex < UINT64_MAX ? info.maxElementIndex + 1u : UINT64_MAX)
                                   : (UINT64_C(1) << 32);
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
    return minFilter == FilterMode::Linear ? static_cast<u32>(GL_LINEAR_MIPMAP_NEAREST)
                                           : static_cast<u32>(GL_NEAREST_MIPMAP_NEAREST);
}

u32 MapAddressToGlImpl(AddressMode mode) noexcept {
    static constexpr u32 kTable[3] = {
            static_cast<u32>(GL_REPEAT),
            static_cast<u32>(GL_MIRRORED_REPEAT),
            static_cast<u32>(GL_CLAMP_TO_EDGE),
    };
    const u32 idx = static_cast<u32>(mode);
    return idx < 3u ? kTable[idx] : static_cast<u32>(GL_CLAMP_TO_EDGE);
}

u32 MapCompareToGlImpl(CompareOp compare) noexcept {
    static constexpr u32 kTable[8] = {
            static_cast<u32>(GL_NEVER),   static_cast<u32>(GL_LESS),     static_cast<u32>(GL_EQUAL),
            static_cast<u32>(GL_LEQUAL),  static_cast<u32>(GL_GREATER),  static_cast<u32>(GL_NOTEQUAL),
            static_cast<u32>(GL_GEQUAL),  static_cast<u32>(GL_ALWAYS),
    };
    const u32 idx = static_cast<u32>(compare);
    return idx < 8u ? kTable[idx] : static_cast<u32>(GL_ALWAYS);
}

u32 MapStencilOpToGlImpl(StencilOp op) noexcept {
    static constexpr u32 kTable[8] = {
            static_cast<u32>(GL_KEEP),      static_cast<u32>(GL_ZERO),      static_cast<u32>(GL_REPLACE),
            static_cast<u32>(GL_INCR),      static_cast<u32>(GL_DECR),      static_cast<u32>(GL_INVERT),
            static_cast<u32>(GL_INCR_WRAP), static_cast<u32>(GL_DECR_WRAP),
    };
    const u32 idx = static_cast<u32>(op);
    return idx < 8u ? kTable[idx] : static_cast<u32>(GL_KEEP);
}

u32 MapBlendFactorToGlImpl(BlendFactor factor) noexcept {
    static constexpr u32 kTable[10] = {
            static_cast<u32>(GL_ZERO),
            static_cast<u32>(GL_ONE),
            static_cast<u32>(GL_SRC_COLOR),
            static_cast<u32>(GL_ONE_MINUS_SRC_COLOR),
            static_cast<u32>(GL_SRC_ALPHA),
            static_cast<u32>(GL_ONE_MINUS_SRC_ALPHA),
            static_cast<u32>(GL_DST_COLOR),
            static_cast<u32>(GL_ONE_MINUS_DST_COLOR),
            static_cast<u32>(GL_DST_ALPHA),
            static_cast<u32>(GL_ONE_MINUS_DST_ALPHA),
    };
    const u32 idx = static_cast<u32>(factor);
    return idx < 10u ? kTable[idx] : static_cast<u32>(GL_ONE);
}

u32 MapBlendOpToGlImpl(BlendOp op) noexcept {
    static constexpr u32 kTable[5] = {
            static_cast<u32>(GL_FUNC_ADD),
            static_cast<u32>(GL_FUNC_SUBTRACT),
            static_cast<u32>(GL_FUNC_REVERSE_SUBTRACT),
            static_cast<u32>(GL_MIN),
            static_cast<u32>(GL_MAX),
    };
    const u32 idx = static_cast<u32>(op);
    return idx < 5u ? kTable[idx] : static_cast<u32>(GL_FUNC_ADD);
}

u32 MapTopologyToGlImpl(PrimitiveTopology topology) noexcept {
    static constexpr u32 kTable[4] = {
            static_cast<u32>(GL_TRIANGLES),
            static_cast<u32>(GL_TRIANGLE_STRIP),
            static_cast<u32>(GL_LINES),
            static_cast<u32>(GL_POINTS),
    };
    const u32 idx = static_cast<u32>(topology);
    return idx < 4u ? kTable[idx] : static_cast<u32>(GL_TRIANGLES);
}

bool IsSamplerType(GLenum type) noexcept {
    return type == GL_SAMPLER_2D || type == GL_SAMPLER_3D || type == GL_SAMPLER_CUBE ||
           type == GL_SAMPLER_2D_ARRAY || type == GL_SAMPLER_2D_SHADOW || type == GL_SAMPLER_CUBE_SHADOW ||
           type == GL_SAMPLER_2D_ARRAY_SHADOW || type == GL_INT_SAMPLER_2D || type == GL_UNSIGNED_INT_SAMPLER_2D ||
           type == GL_INT_SAMPLER_3D || type == GL_UNSIGNED_INT_SAMPLER_3D ||
           type == GL_INT_SAMPLER_CUBE || type == GL_UNSIGNED_INT_SAMPLER_CUBE ||
           type == GL_INT_SAMPLER_2D_ARRAY || type == GL_UNSIGNED_INT_SAMPLER_2D_ARRAY;
}

#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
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
#endif

NOVA_WEBGL2_NOINLINE void ReleaseProgramRef(Impl& impl, u64 programId) noexcept {
    for (size_t i = 0; i < impl.programs.Size(); ++i) {
        GlProgramEntry* entry = impl.programs.TryGet(i);
        if (entry != nullptr && entry->programId == programId) {
            if (entry->refCount > 1u) {
                --entry->refCount;
                return;
            }
            if (entry->glProgram != 0) {
                if (impl.state.knownProgram && impl.state.program == entry->glProgram) {
                    glUseProgram(0);
                    impl.state.knownProgram = false;
                    impl.state.program = 0;
                }
                glDeleteProgram(static_cast<GLuint>(entry->glProgram));
                ++impl.programStats.programsDeleted;
            }
            EraseAt(impl.programs, i);
            impl.programStats.livePrograms = impl.programs.Size();
            return;
        }
    }
}

} // namespace

bool MapGlFormat(Format format, GlFormatMapping& out) noexcept {
    struct Entry {
        Format key;
        GlFormatMapping mapping;
    };
    static constexpr Entry kTable[] = {
            {Format::R8Unorm, {true, GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, 1, false, false, true, true}},
            {Format::RG8Unorm, {true, GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2, 2, false, false, true, true}},
            {Format::RGBA8Unorm, {true, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 4, false, false, true, true}},
            {Format::RGBA8Srgb, {true, GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 4, false, false, true, true}},
            {Format::R16Float, {true, GL_R16F, GL_RED, GL_HALF_FLOAT, 1, 2, false, false, false, true}},
            {Format::RG16Float, {true, GL_RG16F, GL_RG, GL_HALF_FLOAT, 2, 4, false, false, false, true}},
            {Format::RGBA16Float, {true, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 4, 8, false, false, false, true}},
            {Format::R32Float, {true, GL_R32F, GL_RED, GL_FLOAT, 1, 4, false, false, false, false}},
            {Format::D16Unorm, {true, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, 0, 0, true, false, true, false}},
            {Format::D24UnormS8Uint, {true, GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 0, 0, true, true, true, false}},
            {Format::D32Float, {true, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 0, 0, true, false, true, false}},
    };
    out = GlFormatMapping{};
    for (size_t i = 0; i < sizeof(kTable) / sizeof(kTable[0]); ++i) {
        if (kTable[i].key == format) {
            out = kTable[i].mapping;
            return true;
        }
    }
    return false;
}

// Emscripten's GLsync IDs grow monotonically even after glDeleteSync.
// Keep WebGLSync references private to this module and context. This is the
// same FIFO lifetime as inFlightSyncs. No Emscripten GL object table is edited.
EM_JS(uint32_t, NovaGlSync, (int handle, uint32_t op, uint32_t slot, uint32_t capacity), {
    try {
        const owners = NovaGlSync.owners || (NovaGlSync.owners = new Map());
        if (op === 3) {
            owners.delete(handle);
            return 1;
        }
        let pool = owners.get(handle);
        if (op === 0) {
            if (!GL.currentContext || GL.currentContext.handle !== handle || !GLctx) return 0;
            if (!pool) {
                pool = {gl: GLctx, slots: new Array(capacity).fill(null), next: 0};
                owners.set(handle, pool);
            }
            if (pool.gl !== GLctx || pool.slots[pool.next]) return 0;
            const sync = GLctx.fenceSync(0x9117, 0);
            if (!sync) return 0;
            try {
                GLctx.flush();
            } catch (e) {
                GLctx.deleteSync(sync);
                return 0;
            }
            pool.slots[pool.next] = sync;
            const id = pool.next + 1;
            pool.next = id % capacity;
            return id;
        }
        if (!pool || !slot || slot > capacity) return 0;
        const sync = pool.slots[slot - 1];
        if (!sync) return 0;
        if (op === 1) return pool.gl.clientWaitSync(sync, 0, 0);
        if (op !== 2) return 0;
        pool.gl.deleteSync(sync);
        pool.slots[slot - 1] = null;
        return 1;
    } catch (e) {
        return 0;
    }
});

u32 AccessSync(const Impl& impl, SyncOp op, u32 slot) noexcept {
    return NovaGlSync(impl.contextHandle, static_cast<u32>(op), slot, static_cast<u32>(kMaxWebGL2InFlightSyncs));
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

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] NOVA_WEBGL2_NOINLINE Error MakeGlErrorShipping(ErrorCode code, u32 position) noexcept {
    return Error{code, StringView(), StringView(), position};
}
#else
[[nodiscard]] NOVA_WEBGL2_NOINLINE Error MakeGlErrorDev(ErrorCode code, StringView message, u32 position) noexcept {
    return Error{code, StringView("RHI.WebGL2"), message, position};
}

[[nodiscard]] NOVA_WEBGL2_NOINLINE Error MakeGlFailDev(Impl& impl, ErrorCode code, const char* message,
                                                       u32 position) noexcept {
    SetDiag(impl, message);
    return Error{code, StringView("RHI.WebGL2"), impl.lastDiagnostic.View(), position};
}

NOVA_WEBGL2_NOINLINE void SetDiag(Impl& impl, const char* text) noexcept {
    (void)impl.lastDiagnostic.TryAssign(StringView(text == nullptr ? "" : text));
}

NOVA_WEBGL2_NOINLINE void SetDiagGlError(Impl& impl, const char* what, u32 glError) noexcept {
    char buffer[384];
    snprintf(buffer, sizeof(buffer), "%s (GL error 0x%04X)", what == nullptr ? "WebGL2 operation failed" : what,
             glError);
    SetDiag(impl, buffer);
}

NOVA_WEBGL2_NOINLINE void SetDiagCompileFailure(Impl& impl, StringView source, const char* infoLog, bool linkFailure,
                                                u32 glError) noexcept {
    char buffer[1536];
    const char* kind = linkFailure ? "WebGL2 program link failed" : "WebGL2 shader compile failed";
    if (glError != 0) {
        snprintf(buffer, sizeof(buffer), "%s (GL error 0x%04X): %.1024s", kind, glError,
                 infoLog != nullptr ? infoLog : "");
    } else {
        snprintf(buffer, sizeof(buffer), "%s: %.1024s", kind, infoLog != nullptr ? infoLog : "");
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
#endif

NOVA_WEBGL2_NOINLINE void ResetStateCache(Impl& impl, bool countInvalidation) noexcept {
    const WebGL2StateCacheStats savedStats = impl.state.stats;
    impl.state = GlStateCache{};
    impl.state.stats = savedStats;
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        impl.vaoCache[i].valid = false;
        impl.vaoCache[i].key = GlVaoKey{};
    }
    impl.boundVao = 0;
    impl.boundFbo = 0xFFFFFFFFu;
    if (countInvalidation) {
        ++impl.state.stats.invalidations;
    }
}

void InvalidateTextureUnitCache(Impl& impl, u32 unit) noexcept {
    if (unit < kMaxCachedTextureUnits) {
        impl.state.textureUnits[unit].knownTexture = false;
        impl.state.textureUnits[unit].glTexture = 0;
        impl.state.textureUnits[unit].textureHandleRaw = 0;
    }
    impl.state.knownActiveTexture = false;
}

void InvalidateBufferFromCaches(Impl& impl, u64 handleRaw, u32 glBuffer) noexcept {
    for (u32 i = 0; i < kMaxCachedUboBindings; ++i) {
        GlUboCacheSlot& slot = impl.state.uboBindings[i];
        if (slot.known && (slot.bufferHandleRaw == handleRaw || (glBuffer != 0 && slot.glBuffer == glBuffer))) {
            slot = GlUboCacheSlot{};
        }
    }
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        GlVaoCacheSlot& slot = impl.vaoCache[i];
        if (!slot.valid) {
            continue;
        }
        bool match = slot.key.indexHandleRaw == handleRaw || (glBuffer != 0 && slot.key.indexGlBuffer == glBuffer);
        for (u32 a = 0; !match && a < slot.key.attribCount; ++a) {
            if (slot.key.attribs[a].bufferHandleRaw == handleRaw ||
                (glBuffer != 0 && slot.key.attribs[a].glBuffer == glBuffer)) {
                match = true;
            }
        }
        if (match) {
            slot.valid = false;
            slot.key = GlVaoKey{};
            if (impl.boundVao == slot.glVao) {
                impl.boundVao = 0;
            }
        }
    }
}

void InvalidateTextureFromCaches(Impl& impl, u64 handleRaw, u32 glTexture) noexcept {
    for (u32 i = 0; i < kMaxCachedTextureUnits; ++i) {
        GlTextureUnitCacheSlot& slot = impl.state.textureUnits[i];
        if (slot.knownTexture &&
            (slot.textureHandleRaw == handleRaw || (glTexture != 0 && slot.glTexture == glTexture))) {
            slot.knownTexture = false;
            slot.glTexture = 0;
            slot.textureHandleRaw = 0;
        }
    }
}

void InvalidateSamplerFromCaches(Impl& impl, u64 handleRaw, u32 glSampler) noexcept {
    for (u32 i = 0; i < kMaxCachedTextureUnits; ++i) {
        GlTextureUnitCacheSlot& slot = impl.state.textureUnits[i];
        if (slot.knownSampler &&
            (slot.samplerHandleRaw == handleRaw || (glSampler != 0 && slot.glSampler == glSampler))) {
            slot.knownSampler = false;
            slot.glSampler = 0;
            slot.samplerHandleRaw = 0;
        }
    }
}

void ApplyProgram(Impl& impl, u32 program) noexcept {
    if (!impl.forceRebind && impl.state.knownProgram && impl.state.program == program) {
        ++impl.state.stats.programSkips;
        return;
    }
    glUseProgram(static_cast<GLuint>(program));
    impl.state.knownProgram = true;
    impl.state.program = program;
    ++impl.state.stats.programApplies;
}

void SetColorMaskDirect(Impl& impl, u8 mask) noexcept {
    if (!impl.forceRebind && impl.state.knownColorMask && impl.state.colorMask == mask) {
        return;
    }
    glColorMask((mask & 1u) != 0u ? GL_TRUE : GL_FALSE, (mask & 2u) != 0u ? GL_TRUE : GL_FALSE,
                (mask & 4u) != 0u ? GL_TRUE : GL_FALSE, (mask & 8u) != 0u ? GL_TRUE : GL_FALSE);
    impl.state.knownColorMask = true;
    impl.state.colorMask = mask;
}

void SetDepthMaskDirect(Impl& impl, bool writeEnabled) noexcept {
    if (!impl.forceRebind && impl.state.knownDepthMask && impl.state.depthMask == writeEnabled) {
        return;
    }
    glDepthMask(writeEnabled ? GL_TRUE : GL_FALSE);
    impl.state.knownDepthMask = true;
    impl.state.depthMask = writeEnabled;
}

void SetStencilMaskDirect(Impl& impl, u32 writeMask) noexcept {
    const u32 masked = writeMask & 0xFFu;
    if (!impl.forceRebind && impl.state.knownStencilMask && impl.state.stencilWriteMask == masked) {
        return;
    }
    glStencilMaskSeparate(GL_FRONT_AND_BACK, static_cast<GLuint>(masked));
    impl.state.knownStencilMask = true;
    impl.state.stencilWriteMask = masked;
}

void ApplyBlendState(Impl& impl, const BlendState& blend, u8 writeMask) noexcept {
    const u32 srcRGB = MapBlendFactorToGlImpl(blend.color.srcFactor);
    const u32 dstRGB = MapBlendFactorToGlImpl(blend.color.dstFactor);
    const u32 eqRGB = MapBlendOpToGlImpl(blend.color.operation);
    const u32 srcA = MapBlendFactorToGlImpl(blend.alpha.srcFactor);
    const u32 dstA = MapBlendFactorToGlImpl(blend.alpha.dstFactor);
    const u32 eqA = MapBlendOpToGlImpl(blend.alpha.operation);
    const bool blendChanged = impl.forceRebind || !impl.state.knownBlend || impl.state.blendEnabled != blend.enabled ||
                              (blend.enabled && (impl.state.blendSrcRGB != srcRGB ||
                                                 impl.state.blendDstRGB != dstRGB ||
                                                 impl.state.blendSrcAlpha != srcA ||
                                                 impl.state.blendDstAlpha != dstA ||
                                                 impl.state.blendEqRGB != eqRGB ||
                                                 impl.state.blendEqAlpha != eqA));
    const bool maskChanged = impl.forceRebind || !impl.state.knownColorMask || impl.state.colorMask != writeMask;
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

void ApplyDepthState(Impl& impl, const DepthStencilState& ds) noexcept {
    const bool depthEnabled = ds.format != Format::Undefined;
    const u32 depthFunc = depthEnabled ? MapCompareToGlImpl(ds.depthCompare) : static_cast<u32>(GL_ALWAYS);
    const bool testChanged = impl.forceRebind || !impl.state.knownDepthTest || impl.state.depthTest != depthEnabled ||
                             (depthEnabled && impl.state.depthFunc != depthFunc);
    bool maskChanged = false;
    if (depthEnabled) {
        maskChanged = impl.forceRebind || !impl.state.knownDepthMask || impl.state.depthMask != ds.depthWriteEnabled;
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
        glDepthMask(ds.depthWriteEnabled ? GL_TRUE : GL_FALSE);
        impl.state.knownDepthMask = true;
        impl.state.depthMask = ds.depthWriteEnabled;
    }
    ++impl.state.stats.depthApplies;
}

void ApplyStencilState(Impl& impl, const DepthStencilState& ds) noexcept {
    const bool enabled = ds.stencilEnabled;
    const u32 frontFunc = MapCompareToGlImpl(ds.stencilFront.compare);
    const u32 backFunc = MapCompareToGlImpl(ds.stencilBack.compare);
    const u32 frontFail = MapStencilOpToGlImpl(ds.stencilFront.failOp);
    const u32 frontDepthFail = MapStencilOpToGlImpl(ds.stencilFront.depthFailOp);
    const u32 frontPass = MapStencilOpToGlImpl(ds.stencilFront.passOp);
    const u32 backFail = MapStencilOpToGlImpl(ds.stencilBack.failOp);
    const u32 backDepthFail = MapStencilOpToGlImpl(ds.stencilBack.depthFailOp);
    const u32 backPass = MapStencilOpToGlImpl(ds.stencilBack.passOp);
    const u32 ref = ds.stencilReference & 0xFFu;
    const u32 readMask = ds.stencilReadMask & 0xFFu;
    const u32 writeMask = ds.stencilWriteMask & 0xFFu;

    const bool unchanged = !impl.forceRebind && impl.state.knownStencil && impl.state.stencilEnabled == enabled &&
                           (!enabled ||
                            (impl.state.stencilFrontFunc == frontFunc && impl.state.stencilBackFunc == backFunc &&
                             impl.state.stencilRef == ref && impl.state.stencilReadMask == readMask &&
                             impl.state.knownStencilMask && impl.state.stencilWriteMask == writeMask &&
                             impl.state.stencilFrontFail == frontFail &&
                             impl.state.stencilFrontDepthFail == frontDepthFail &&
                             impl.state.stencilFrontPass == frontPass && impl.state.stencilBackFail == backFail &&
                             impl.state.stencilBackDepthFail == backDepthFail &&
                             impl.state.stencilBackPass == backPass));
    if (unchanged) {
        ++impl.state.stats.stencilSkips;
        return;
    }
    if (enabled) {
        glEnable(GL_STENCIL_TEST);
        glStencilFuncSeparate(GL_FRONT, static_cast<GLenum>(frontFunc), static_cast<GLint>(ref),
                              static_cast<GLuint>(readMask));
        glStencilFuncSeparate(GL_BACK, static_cast<GLenum>(backFunc), static_cast<GLint>(ref),
                              static_cast<GLuint>(readMask));
        glStencilOpSeparate(GL_FRONT, static_cast<GLenum>(frontFail), static_cast<GLenum>(frontDepthFail),
                            static_cast<GLenum>(frontPass));
        glStencilOpSeparate(GL_BACK, static_cast<GLenum>(backFail), static_cast<GLenum>(backDepthFail),
                            static_cast<GLenum>(backPass));
        glStencilMaskSeparate(GL_FRONT_AND_BACK, static_cast<GLuint>(writeMask));
        impl.state.knownStencilMask = true;
        impl.state.stencilWriteMask = writeMask;
    } else {
        glDisable(GL_STENCIL_TEST);
    }
    impl.state.knownStencil = true;
    impl.state.stencilEnabled = enabled;
    impl.state.stencilFrontFunc = frontFunc;
    impl.state.stencilBackFunc = backFunc;
    impl.state.stencilRef = ref;
    impl.state.stencilReadMask = readMask;
    impl.state.stencilFrontFail = frontFail;
    impl.state.stencilFrontDepthFail = frontDepthFail;
    impl.state.stencilFrontPass = frontPass;
    impl.state.stencilBackFail = backFail;
    impl.state.stencilBackDepthFail = backDepthFail;
    impl.state.stencilBackPass = backPass;
    ++impl.state.stats.stencilApplies;
}

void ApplyCullState(Impl& impl, const GlPipelineEntry& pipeline, bool invertFrontFace) noexcept {
    const bool enabled = pipeline.cullMode != static_cast<u8>(CullMode::None);
    u32 cullFace = static_cast<u32>(GL_BACK);
    if (pipeline.cullMode == static_cast<u8>(CullMode::Front)) {
        cullFace = static_cast<u32>(GL_FRONT);
    }
    const bool logicalCw = pipeline.frontFace == static_cast<u8>(FrontFace::Clockwise);
    const bool effectiveCw = invertFrontFace ? !logicalCw : logicalCw;
    const u32 frontFace = effectiveCw ? static_cast<u32>(GL_CW) : static_cast<u32>(GL_CCW);
    if (!impl.forceRebind && impl.state.knownCull && impl.state.cullEnabled == enabled &&
        impl.state.frontFace == frontFace && (!enabled || impl.state.cullFace == cullFace)) {
        ++impl.state.stats.cullSkips;
        return;
    }
    if (enabled) {
        glEnable(GL_CULL_FACE);
        glCullFace(static_cast<GLenum>(cullFace));
    } else {
        glDisable(GL_CULL_FACE);
    }
    glFrontFace(static_cast<GLenum>(frontFace));
    impl.state.knownCull = true;
    impl.state.cullEnabled = enabled;
    impl.state.cullFace = cullFace;
    impl.state.frontFace = frontFace;
    ++impl.state.stats.cullApplies;
}

void ApplyScissorState(Impl& impl, bool enabled, i32 x, i32 y, i32 width, i32 height) noexcept {
    if (!impl.forceRebind && impl.state.knownScissor && impl.state.scissorEnabled == enabled &&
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
    if (!impl.forceRebind && impl.state.knownViewport && impl.state.viewportX == x && impl.state.viewportY == y &&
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

void ApplyUboBinding(Impl& impl, u32 blockPoint, u32 glBuffer, u64 handleRaw, u32 offset, u32 size) noexcept {
    if (!impl.forceRebind && blockPoint < kMaxCachedUboBindings) {
        const GlUboCacheSlot& slot = impl.state.uboBindings[blockPoint];
        if (slot.known && slot.glBuffer == glBuffer && slot.bufferHandleRaw == handleRaw &&
            slot.offset == offset && slot.size == size) {
            ++impl.state.stats.uboSkips;
            return;
        }
    }
    glBindBufferRange(GL_UNIFORM_BUFFER, blockPoint, static_cast<GLuint>(glBuffer),
                      static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(size));
    if (blockPoint < kMaxCachedUboBindings) {
        GlUboCacheSlot& slot = impl.state.uboBindings[blockPoint];
        slot.known = true;
        slot.glBuffer = glBuffer;
        slot.bufferHandleRaw = handleRaw;
        slot.offset = offset;
        slot.size = size;
    }
    ++impl.state.stats.uboApplies;
}

void ApplyTextureUnitBinding(Impl& impl, u32 unit, u32 glTarget, u32 glTexture, u64 texHandleRaw,
                             u32 glSampler, u64 samplerHandleRaw) noexcept {
    bool texHit = false;
    bool sampHit = false;
    if (!impl.forceRebind && unit < kMaxCachedTextureUnits) {
        const GlTextureUnitCacheSlot& slot = impl.state.textureUnits[unit];
        texHit = slot.knownTexture && slot.glTarget == glTarget && slot.glTexture == glTexture &&
                 slot.textureHandleRaw == texHandleRaw;
        sampHit = slot.knownSampler && slot.glSampler == glSampler && slot.samplerHandleRaw == samplerHandleRaw;
    }
    if (texHit && sampHit) {
        ++impl.state.stats.textureSkips;
        return;
    }
    if (!texHit) {
        if (impl.forceRebind || !impl.state.knownActiveTexture || impl.state.activeTextureUnit != unit) {
            glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + static_cast<GLint>(unit)));
            impl.state.knownActiveTexture = true;
            impl.state.activeTextureUnit = unit;
        }
        glBindTexture(static_cast<GLenum>(glTarget), static_cast<GLuint>(glTexture));
        if (unit < kMaxCachedTextureUnits) {
            GlTextureUnitCacheSlot& slot = impl.state.textureUnits[unit];
            slot.knownTexture = true;
            slot.glTarget = glTarget;
            slot.glTexture = glTexture;
            slot.textureHandleRaw = texHandleRaw;
        }
    }
    if (!sampHit) {
        glBindSampler(unit, static_cast<GLuint>(glSampler));
        if (unit < kMaxCachedTextureUnits) {
            GlTextureUnitCacheSlot& slot = impl.state.textureUnits[unit];
            slot.knownSampler = true;
            slot.glSampler = glSampler;
            slot.samplerHandleRaw = samplerHandleRaw;
        }
    }
    ++impl.state.stats.textureApplies;
}

bool InitializeGlRuntime(WebGL2Device& device, Impl& impl) noexcept {
    const u32 epoch = device.GetEpoch();
    if (impl.buffers.Initialize(impl.allocator, DeviceBase::kInitialBufferCapacity, epoch).IsErr() ||
        impl.textures.Initialize(impl.allocator, DeviceBase::kInitialTextureCapacity, epoch).IsErr() ||
        impl.samplers.Initialize(impl.allocator, DeviceBase::kInitialSamplerCapacity, epoch).IsErr() ||
        impl.shaders.Initialize(impl.allocator, DeviceBase::kInitialShaderCapacity, epoch).IsErr() ||
        impl.pipelines.Initialize(impl.allocator, DeviceBase::kInitialPipelineCapacity, epoch).IsErr() ||
        !impl.programs.Reserve(64) || !impl.fbos.Reserve(32) || !impl.inFlightSyncs.Reserve(32)) {
        NOVA_GL_SET_DIAG(impl, "WebGL2 runtime reserve failed");
        return false;
    }
    impl.programs.Clear();
    impl.fbos.Clear();
    impl.inFlightSyncs.Clear();
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        impl.vaoCache[i] = GlVaoCacheSlot{};
    }
    impl.syncFaulted = false;
    impl.syncStats.inFlightBatches = 0u;
    impl.syncStats.syncFaulted = false;
    impl.programStats.livePrograms = 0u;
    impl.forcedFenceTimeoutPolls = 0u;
    impl.failNextFenceWait = false;
    impl.failNextFenceCreate = false;
    impl.scratchVao = 0;
    impl.boundVao = 0;
    impl.scratchEnabledAttribMask = 0;
    impl.tempFbo = 0;
    impl.boundFbo = 0;
    impl.lastUnpackAlignment = 4;
    impl.lastGlError = 0;
    impl.hasDefaultFramebuffer = false;
    impl.defaultFramebuffer = WebGL2DefaultFramebuffer{};
    ResetStateCache(impl, false);
    glGenVertexArrays(1, &impl.scratchVao);
    glGenFramebuffers(1, &impl.tempFbo);
    if (impl.scratchVao == 0) {
        NOVA_GL_SET_DIAG(impl, "WebGL2 vertex array object creation failed");
        return false;
    }
    glBindVertexArray(impl.scratchVao);
    impl.boundVao = impl.scratchVao;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    impl.boundFbo = 0;
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMaskSeparate(GL_FRONT_AND_BACK, 0xFFu);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 runtime initialization failed", error);
        return false;
    }
    impl.runtimeReady = true;
    return true;
}

NOVA_WEBGL2_NOINLINE void DestroyGlObjectsAndRuntime(Impl& impl) noexcept {
    auto deleteBufferEntry = [](const GlBufferEntry& e) {
        if (e.glBuffer != 0) {
            GLuint id = e.glBuffer;
            glDeleteBuffers(1, &id);
        }
    };
    for (const auto& s : impl.buffers.LiveSlots()) {
        if (s.occupied) deleteBufferEntry(s.object);
    }
    for (const auto& b : impl.buffers.RetiredBuckets()) {
        if (b.occupied) deleteBufferEntry(b.object);
    }

    auto deleteTextureEntry = [](const GlTextureEntry& e) {
        if (!e.isDefaultFramebuffer && e.glTexture != 0) {
            GLuint id = e.glTexture;
            glDeleteTextures(1, &id);
        }
    };
    for (const auto& s : impl.textures.LiveSlots()) {
        if (s.occupied) deleteTextureEntry(s.object);
    }
    for (const auto& b : impl.textures.RetiredBuckets()) {
        if (b.occupied) deleteTextureEntry(b.object);
    }

    auto deleteSamplerEntry = [](const GlSamplerEntry& e) {
        if (e.glSampler != 0) {
            GLuint id = e.glSampler;
            glDeleteSamplers(1, &id);
        }
    };
    for (const auto& s : impl.samplers.LiveSlots()) {
        if (s.occupied) deleteSamplerEntry(s.object);
    }
    for (const auto& b : impl.samplers.RetiredBuckets()) {
        if (b.occupied) deleteSamplerEntry(b.object);
    }

    auto deleteShaderEntry = [](const GlShaderEntry& e) {
        if (e.glShader != 0) {
            glDeleteShader(static_cast<GLuint>(e.glShader));
        }
    };
    for (const auto& s : impl.shaders.LiveSlots()) {
        if (s.occupied) deleteShaderEntry(s.object);
    }
    for (const auto& b : impl.shaders.RetiredBuckets()) {
        if (b.occupied) deleteShaderEntry(b.object);
    }

    for (size_t i = 0; i < impl.programs.Size(); ++i) {
        GlProgramEntry* entry = impl.programs.TryGet(i);
        if (entry != nullptr && entry->glProgram != 0) {
            glDeleteProgram(static_cast<GLuint>(entry->glProgram));
            ++impl.programStats.programsDeleted;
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
        if (entry != nullptr && entry->slot != 0u && AccessSync(impl, SyncOp::Delete, entry->slot) != 0u) {
            ++impl.syncStats.fencesDeleted;
        }
    }
    impl.inFlightSyncs.Clear();
    impl.syncStats.inFlightBatches = 0u;
    impl.syncStats.syncFaulted = false;
    impl.syncFaulted = false;
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        if (impl.vaoCache[i].glVao != 0) {
            GLuint id = impl.vaoCache[i].glVao;
            glDeleteVertexArrays(1, &id);
        }
        impl.vaoCache[i] = GlVaoCacheSlot{};
    }
    if (impl.unpackRowBuffer != 0) {
        glDeleteBuffers(1, &impl.unpackRowBuffer);
        impl.unpackRowBuffer = 0;
        impl.unpackRowCapacity = 0;
    }
    if (impl.scratchVao != 0) {
        GLuint id = impl.scratchVao;
        glDeleteVertexArrays(1, &id);
    }
    if (impl.tempFbo != 0) {
        GLuint id = impl.tempFbo;
        glDeleteFramebuffers(1, &id);
    }
    ClearGlMapsWithoutDelete(impl);
}

NOVA_WEBGL2_NOINLINE void ClearGlMapsWithoutDelete(Impl& impl) noexcept {
    (void)AccessSync(impl, SyncOp::ForgetContext);
    impl.buffers.Clear();
    impl.textures.Clear();
    impl.samplers.Clear();
    impl.shaders.Clear();
    impl.pipelines.Clear();
    impl.programs.Clear();
    impl.programStats.livePrograms = 0u;
    impl.fbos.Clear();
    impl.inFlightSyncs.Clear();
    for (u32 i = 0; i < kMaxCachedVaos; ++i) {
        impl.vaoCache[i] = GlVaoCacheSlot{};
    }
    impl.syncFaulted = false;
    impl.syncStats.inFlightBatches = 0u;
    impl.syncStats.syncFaulted = false;
    impl.forcedFenceTimeoutPolls = 0u;
    impl.failNextFenceWait = false;
    impl.failNextFenceCreate = false;
    impl.scratchVao = 0;
    impl.boundVao = 0;
    impl.tempFbo = 0;
    impl.boundFbo = 0;
    impl.scratchEnabledAttribMask = 0;
    impl.unpackRowBuffer = 0;
    impl.unpackRowCapacity = 0;
    impl.lastGlError = 0;
    impl.hasDefaultFramebuffer = false;
    impl.defaultFramebuffer = WebGL2DefaultFramebuffer{};
    impl.runtimeReady = false;
    ResetStateCache(impl, false);
}

bool CompileGlShader(u32& outShader, StringView source, ShaderStage stage, Impl& impl) noexcept {
    outShader = 0;
    if (source.Data() == nullptr || source.Size() == 0) {
        NOVA_GL_SET_DIAG(impl, "shader source is empty");
        return false;
    }
    const GLenum glStage = stage == ShaderStage::Vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
    const GLuint shader = glCreateShader(glStage);
    if (shader == 0) {
        NOVA_GL_SET_DIAG(impl, "glCreateShader failed");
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
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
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
#else
        (void)impl;
#endif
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
        NOVA_GL_SET_DIAG(impl, "glCreateProgram failed");
        return false;
    }
    glAttachShader(program, static_cast<GLuint>(vertexShader));
    glAttachShader(program, static_cast<GLuint>(fragmentShader));
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    const u32 error = DrainGlError();
    if (linked == 0 || error != 0) {
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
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
#else
        (void)impl;
        (void)vertexSource;
        (void)fragmentSource;
#endif
        glDeleteProgram(program);
        (void)DrainGlError();
        return false;
    }
    outProgram = static_cast<u32>(program);
    return true;
}

bool InsertSamplerUniform(Impl& impl, GlProgramEntry& prog, const char* name, size_t length, i32 location) noexcept {
    (void)impl;
    if (prog.samplerUniformCount >= kMaxPipelineSamplers) {
        NOVA_GL_SET_DIAG(impl, "WebGL2 program active sampler uniform count exceeds kMaxPipelineSamplers");
        return false;
    }
    if (length == 0u || length >= sizeof(GlSamplerUniform::name)) {
        NOVA_GL_SET_DIAG(impl, "WebGL2 program sampler uniform name is empty or exceeds 127-byte reflection buffer");
        return false;
    }
    u32 position = prog.samplerUniformCount;
    while (position > 0 && strcmp(prog.samplerUniforms[position - 1u].name, name) > 0) {
        prog.samplerUniforms[position] = prog.samplerUniforms[position - 1u];
        --position;
    }
    GlSamplerUniform item;
    memcpy(item.name, name, length);
    item.name[length] = '\0';
    item.location = location;
    item.textureUnit = 0;
    prog.samplerUniforms[position] = item;
    ++prog.samplerUniformCount;
    return true;
}

bool InsertUniformBlock(Impl& impl, GlProgramEntry& prog, const char* name, size_t length, u32 index,
                        u32 dataSize) noexcept {
    (void)impl;
    if (prog.blockCount >= kMaxPipelineBlocks) {
        NOVA_GL_SET_DIAG(impl, "WebGL2 program active uniform block count exceeds kMaxPipelineBlocks");
        return false;
    }
    if (length == 0u || length >= sizeof(GlUniformBlock::name)) {
        NOVA_GL_SET_DIAG(impl, "WebGL2 program uniform block name is empty or exceeds 127-byte reflection buffer");
        return false;
    }
    u32 position = prog.blockCount;
    while (position > 0 && strcmp(prog.blocks[position - 1u].name, name) > 0) {
        prog.blocks[position] = prog.blocks[position - 1u];
        --position;
    }
    GlUniformBlock block;
    memcpy(block.name, name, length);
    block.name[length] = '\0';
    block.index = index;
    block.dataSize = dataSize;
    block.glBindingPoint = 0;
    prog.blocks[position] = block;
    ++prog.blockCount;
    return true;
}

bool IsIntegerAttribType(GLenum type) noexcept {
    return type == GL_INT || type == GL_INT_VEC2 || type == GL_INT_VEC3 || type == GL_INT_VEC4 ||
           type == GL_UNSIGNED_INT || type == GL_UNSIGNED_INT_VEC2 || type == GL_UNSIGNED_INT_VEC3 ||
           type == GL_UNSIGNED_INT_VEC4;
}

NOVA_WEBGL2_NOINLINE bool ReflectProgram(Impl& impl, GlProgramEntry& prog, u32 program) noexcept {
    const GLuint glProgram = static_cast<GLuint>(program);
    prog.samplerUniformCount = 0;
    prog.blockCount = 0;
    prog.integerAttribMask = 0;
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
            prog.integerAttribMask |= (1u << static_cast<u32>(location));
        }
    }
    GLint uniformCount = 0;
    glGetProgramiv(glProgram, GL_ACTIVE_UNIFORMS, &uniformCount);
    for (GLint i = 0; i < uniformCount; ++i) {
        char name[129];
        GLsizei length = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(glProgram, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length, &size,
                           &type, name);
        name[sizeof(name) - 1u] = '\0';
        (void)size;
        if (!IsSamplerType(type)) {
            continue;
        }
        if (length <= 0 || static_cast<size_t>(length) >= sizeof(GlSamplerUniform::name)) {
            NOVA_GL_SET_DIAG(impl, "WebGL2 active sampler uniform name truncated during reflection");
            return false;
        }
        const GLint location = glGetUniformLocation(glProgram, name);
        if (!InsertSamplerUniform(impl, prog, name, static_cast<size_t>(length), static_cast<i32>(location))) {
            return false;
        }
    }
    GLint blockCount = 0;
    glGetProgramiv(glProgram, GL_ACTIVE_UNIFORM_BLOCKS, &blockCount);
    for (GLint i = 0; i < blockCount; ++i) {
        char name[129];
        GLsizei length = 0;
        glGetActiveUniformBlockName(glProgram, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length,
                                    name);
        name[sizeof(name) - 1u] = '\0';
        if (length <= 0 || static_cast<size_t>(length) >= sizeof(GlUniformBlock::name)) {
            NOVA_GL_SET_DIAG(impl, "WebGL2 active uniform block name truncated during reflection");
            return false;
        }
        GLint dataSize = 0;
        glGetActiveUniformBlockiv(glProgram, static_cast<GLuint>(i), GL_UNIFORM_BLOCK_DATA_SIZE, &dataSize);
        if (!InsertUniformBlock(impl, prog, name, static_cast<size_t>(length), static_cast<u32>(i),
                                static_cast<u32>(dataSize > 0 ? dataSize : 0))) {
            return false;
        }
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 program reflection failed", error);
        return false;
    }
    return true;
}

namespace {

struct ScopedProgramScratch {
    AllocatorContext allocator{};
    GlProgramEntry* ptr = nullptr;

    explicit ScopedProgramScratch(AllocatorContext alloc) noexcept : allocator(alloc) {
        void* raw = allocator.AllocateRaw(sizeof(GlProgramEntry), alignof(GlProgramEntry));
        if (raw != nullptr) {
            ptr = ::new (raw) GlProgramEntry();
        }
    }
    ~ScopedProgramScratch() noexcept {
        if (ptr != nullptr) {
            ptr->~GlProgramEntry();
            (void)allocator.DeallocateRaw(ptr, sizeof(GlProgramEntry), alignof(GlProgramEntry));
            ptr = nullptr;
        }
    }
    ScopedProgramScratch(const ScopedProgramScratch&) = delete;
    ScopedProgramScratch& operator=(const ScopedProgramScratch&) = delete;
};

void DeleteGlProgramSafe(Impl& impl, u32 glProgram) noexcept {
    if (glProgram == 0) {
        return;
    }
    if (impl.state.knownProgram && impl.state.program == glProgram) {
        glUseProgram(0);
        impl.state.knownProgram = false;
        impl.state.program = 0;
    }
    glDeleteProgram(static_cast<GLuint>(glProgram));
}

NOVA_WEBGL2_NOINLINE void MixHashBytes(u64& h, const u8* data, size_t size) noexcept {
    for (size_t i = 0; i < size; ++i) {
        h ^= static_cast<u64>(data[i]);
        h *= 1099511628211ull;
    }
}

NOVA_WEBGL2_NOINLINE void MixHashU32(u64& h, u32 v) noexcept {
    const u8 bytes[4] = {
            static_cast<u8>(v & 0xFFu),
            static_cast<u8>((v >> 8u) & 0xFFu),
            static_cast<u8>((v >> 16u) & 0xFFu),
            static_cast<u8>((v >> 24u) & 0xFFu),
    };
    MixHashBytes(h, bytes, 4u);
}

NOVA_WEBGL2_NOINLINE void MixHashStr(u64& h, StringView s) noexcept {
    MixHashU32(h, static_cast<u32>(s.Size()));
    if (s.Data() != nullptr && s.Size() > 0u) {
        MixHashBytes(h, reinterpret_cast<const u8*>(s.Data()), s.Size());
    }
}

NOVA_WEBGL2_NOINLINE u64 HashOwnedProgramDesc(const OwnedPipelineProgramDesc& pd) noexcept {
    u64 h = 14695981039346656037ull;
    auto mixByte = [&](u8 b) noexcept { MixHashBytes(h, &b, 1u); };
    auto mixU32 = [&](u32 v) noexcept { MixHashU32(h, v); };
    auto mixStr = [&](StringView s) noexcept { MixHashStr(h, s); };
    auto mixDigest = [&](const Digest256& d) noexcept { MixHashBytes(h, d.bytes, 32u); };
    mixU32(static_cast<u32>(pd.targetBackend));
    mixU32(static_cast<u32>(pd.outputOrientation));
    mixDigest(pd.vertexPayloadDigest);
    mixDigest(pd.fragmentPayloadDigest);
    mixU32(static_cast<u32>(pd.inputs.Size()));
    for (size_t i = 0; i < pd.inputs.Size(); ++i) {
        const PipelineShaderInputDesc* inp = pd.inputs.TryGet(i);
        if (inp != nullptr) {
            mixU32(inp->location);
            mixU32(static_cast<u32>(inp->scalar));
            mixU32(inp->components);
        }
    }
    mixU32(static_cast<u32>(pd.uniformRanges.Size()));
    for (size_t i = 0; i < pd.uniformRanges.Size(); ++i) {
        const PipelineUniformRangeDesc* r = pd.uniformRanges.TryGet(i);
        if (r != nullptr) {
            mixU32(r->group);
            mixU32(r->binding);
            mixU32(static_cast<u32>(r->visibility));
            mixU32(r->byteOffset);
            mixU32(r->byteSize);
            mixU32(r->blockByteSize);
            mixU32(r->arrayStride);
            mixU32(r->matrixStride);
            mixByte(r->rowMajor ? 1u : 0u);
        }
    }
    mixU32(static_cast<u32>(pd.uniformBlocks.Size()));
    for (size_t i = 0; i < pd.uniformBlocks.Size(); ++i) {
        const OwnedPipelineUniformBlockMapping* m = pd.uniformBlocks.TryGet(i);
        if (m != nullptr) {
            mixU32(m->group);
            mixU32(m->binding);
            mixU32(m->bindingPoint);
            mixU32(static_cast<u32>(m->visibility));
            mixU32(m->byteSize);
            mixU32(m->aliasCount);
            for (u32 a = 0; a < m->aliasCount && a < 2u; ++a) {
                mixU32(static_cast<u32>(m->aliases[a].stage));
                mixByte(m->aliases[a].mayOptimize ? 1u : 0u);
                mixStr(m->aliases[a].name.View());
            }
        }
    }
    mixU32(static_cast<u32>(pd.combinedSamplers.Size()));
    for (size_t i = 0; i < pd.combinedSamplers.Size(); ++i) {
        const OwnedPipelineCombinedSamplerMapping* c = pd.combinedSamplers.TryGet(i);
        if (c != nullptr) {
            mixU32(c->imageGroup);
            mixU32(c->imageBinding);
            mixU32(c->samplerGroup);
            mixU32(c->samplerBinding);
            mixU32(c->textureUnit);
            mixU32(static_cast<u32>(c->visibility));
            mixU32(c->aliasCount);
            for (u32 a = 0; a < c->aliasCount && a < 2u; ++a) {
                mixU32(static_cast<u32>(c->aliases[a].stage));
                mixByte(c->aliases[a].mayOptimize ? 1u : 0u);
                mixStr(c->aliases[a].name.View());
            }
        }
    }
    return h;
}

// Resolves binding plan and programs link-time glUniformBlockBinding + glUniform1i once.
NOVA_WEBGL2_NOINLINE bool BuildAndBindProgramPlan(Impl& impl, const WebGL2ContextInfo& contextInfo, const Limits& limits,
                             const RenderPipelineInfo& pipelineInfo, const PipelineLayoutHandle layoutHandle,
                             const WebGL2Device& device, GlProgramEntry& prog,
                             ErrorCode& outError) noexcept {
    outError = ErrorCode::Ok;
    prog.bindingPlan = GlBindingPlan{};

    const Result<u32> groupCountRes = device.GetPipelineLayoutGroupCount(layoutHandle);
    if (groupCountRes.IsErr()) {
        outError = groupCountRes.Code();
        NOVA_GL_SET_DIAG(impl, "pipeline layout handle is stale or invalid");
        return false;
    }
    const u32 groupCount = groupCountRes.Value();
    if (groupCount > 4u) {
        outError = ErrorCode::OutOfCapacity;
        NOVA_GL_SET_DIAG(impl, "pipeline layout exposes more than four bind groups");
        return false;
    }
    prog.bindingPlan.groupCount = groupCount;
    for (u32 g = 0; g < groupCount; ++g) {
        const Result<BindGroupLayoutHandle> grpRes = device.GetPipelineLayoutGroup(layoutHandle, g);
        if (grpRes.IsErr()) {
            outError = grpRes.Code();
            NOVA_GL_SET_DIAG(impl, "pipeline layout bind group handle unavailable");
            return false;
        }
        prog.bindingPlan.groupLayouts[g] = grpRes.Value();
    }

    const GLuint glProgram = static_cast<GLuint>(prog.glProgram);

    if (pipelineInfo.hasProgramDesc) {
        const OwnedPipelineProgramDesc& pd = pipelineInfo.programDesc;
        if (pd.targetBackend != BackendType::Auto && pd.targetBackend != BackendType::WebGL2) {
            outError = ErrorCode::UnsupportedPlatform;
            NOVA_GL_SET_DIAG(impl, "program descriptor target backend does not match WebGL2");
            return false;
        }
        // Validate explicit shader input scalar types against reflected GL integer inputs.
        for (size_t i = 0; i < pd.inputs.Size(); ++i) {
            const PipelineShaderInputDesc* inp = pd.inputs.TryGet(i);
            if (inp == nullptr || inp->location >= 32u) {
                outError = ErrorCode::InvalidArgument;
                NOVA_GL_SET_DIAG(impl, "program descriptor shader input location out of range");
                return false;
            }
            const bool declaredInt = inp->scalar == ShaderScalarType::Int32 || inp->scalar == ShaderScalarType::Uint32;
            const bool glInt = (prog.integerAttribMask & (1u << inp->location)) != 0u;
            if (glInt && !declaredInt) {
                outError = ErrorCode::InvalidArgument;
                NOVA_GL_SET_DIAG(impl, "program descriptor input scalar mismatches reflected GL integer vertex attribute");
                return false;
            }
        }

        // Helper to locate reflected UBO or sampler by exact ESSL name (blocks non-sampler uniform spoofing).
        auto findReflectedBlock = [&](StringView name) noexcept -> i32 {
            for (u32 rb = 0; rb < prog.blockCount; ++rb) {
                if (name.Equals(StringView(prog.blocks[rb].name))) {
                    return static_cast<i32>(rb);
                }
            }
            return -1;
        };
        auto findReflectedSampler = [&](StringView name) noexcept -> i32 {
            for (u32 rs = 0; rs < prog.samplerUniformCount; ++rs) {
                if (name.Equals(StringView(prog.samplerUniforms[rs].name))) {
                    return static_cast<i32>(rs);
                }
            }
            return -1;
        };

        // Explicit UBO mappings (link-time glUniformBlockBinding).
        if (pd.uniformBlocks.Size() > kMaxPipelineBlocks ||
            pd.uniformBlocks.Size() > static_cast<size_t>(contextInfo.maxUniformBufferBindings)) {
            outError = ErrorCode::OutOfCapacity;
            NOVA_GL_SET_DIAG(impl, "program descriptor uniform block count exceeds probed WebGL2 limit");
            return false;
        }
        bool claimedBlock[kMaxPipelineBlocks]{};
        for (size_t i = 0; i < pd.uniformBlocks.Size(); ++i) {
            const OwnedPipelineUniformBlockMapping* m = pd.uniformBlocks.TryGet(i);
            if (m == nullptr || m->group >= groupCount ||
                m->bindingPoint >= static_cast<u32>(contextInfo.maxUniformBufferBindings) ||
                m->aliasCount == 0u || m->aliasCount > 2u) {
                outError = ErrorCode::InvalidArgument;
                NOVA_GL_SET_DIAG(impl, "program descriptor uniform block mapping out of range");
                return false;
            }
            if (m->byteSize > limits.maxUniformBufferBindingSize) {
                outError = ErrorCode::OutOfCapacity;
                NOVA_GL_SET_DIAG(impl, "program descriptor uniform block byteSize exceeds probed MAX_UNIFORM_BLOCK_SIZE");
                return false;
            }
            for (u32 a = 0; a < m->aliasCount; ++a) {
                const StringView aliasName = m->aliases[a].name.View();
                if (aliasName.IsEmpty() || aliasName.Size() >= sizeof(GlUniformBlock::name) ||
                    aliasName.ContainsEmbeddedNul()) {
                    outError = ErrorCode::InvalidArgument;
                    NOVA_GL_SET_DIAG(impl, "program descriptor uniform block alias name is invalid");
                    return false;
                }
            }
            const bool sameAlias =
                    (m->aliasCount == 2u) && m->aliases[0].name.View().Equals(m->aliases[1].name.View());
            const u32 iterCount = sameAlias ? 1u : m->aliasCount;
            bool boundAny = false;
            u32 reflectedSize = m->byteSize;
            for (u32 a = 0; a < iterCount; ++a) {
                const StringView aliasName = m->aliases[a].name.View();
                const bool mayOptimize = sameAlias ? (m->aliases[0].mayOptimize && m->aliases[1].mayOptimize)
                                                   : m->aliases[a].mayOptimize;
                const i32 rb = findReflectedBlock(aliasName);
                if (rb < 0) {
                    if (!mayOptimize) {
                        outError = ErrorCode::InvalidArgument;
                        NOVA_GL_SET_DIAG(impl, "required uniform block alias from program descriptor not found in linked WebGL2 program");
                        return false;
                    }
                    continue;
                }
                if (claimedBlock[rb]) {
                    outError = ErrorCode::AlreadyExists;
                    NOVA_GL_SET_DIAG(impl, "duplicate uniform block alias name across program descriptor mappings");
                    return false;
                }
                const u32 dataSize = prog.blocks[rb].dataSize;
                if (dataSize > limits.maxUniformBufferBindingSize) {
                    outError = ErrorCode::OutOfCapacity;
                    NOVA_GL_SET_DIAG(impl, "reflected uniform block data size exceeds probed MAX_UNIFORM_BLOCK_SIZE");
                    return false;
                }
                if (m->byteSize > 0u && dataSize > m->byteSize) {
                    outError = ErrorCode::InvalidArgument;
                    NOVA_GL_SET_DIAG(impl, "reflected uniform block data size exceeds program descriptor byteSize");
                    return false;
                }
                if (dataSize > reflectedSize) {
                    reflectedSize = dataSize;
                }
                glUniformBlockBinding(glProgram, prog.blocks[rb].index, m->bindingPoint);
                ++impl.state.stats.linkTimeUniformBindings;
                prog.blocks[rb].glBindingPoint = m->bindingPoint;
                claimedBlock[rb] = true;
                boundAny = true;
            }
            if (boundAny) {
                GlBindingPlan::UboSlot slot;
                slot.group = m->group;
                slot.binding = m->binding;
                slot.blockPoint = m->bindingPoint;
                slot.minByteSize = reflectedSize;
                prog.bindingPlan.ubos[prog.bindingPlan.uboCount++] = slot;
            }
        }
        for (u32 rb = 0; rb < prog.blockCount; ++rb) {
            if (!claimedBlock[rb]) {
                outError = ErrorCode::InvalidArgument;
                NOVA_GL_SET_DIAG(impl, "active reflected WebGL2 uniform block is unmapped in program descriptor");
                return false;
            }
        }

        // Explicit combined texture+sampler mappings (supports single-image dual-sampler!).
        if (pd.combinedSamplers.Size() > kMaxPipelineSamplers ||
            pd.combinedSamplers.Size() > static_cast<size_t>(contextInfo.maxCombinedTextureImageUnits)) {
            outError = ErrorCode::OutOfCapacity;
            NOVA_GL_SET_DIAG(impl, "program descriptor combined sampler count exceeds probed WebGL2 limit");
            return false;
        }
        u32 vertexUnits = 0;
        u32 fragmentUnits = 0;
        for (size_t i = 0; i < pd.combinedSamplers.Size(); ++i) {
            const OwnedPipelineCombinedSamplerMapping* c = pd.combinedSamplers.TryGet(i);
            if (c == nullptr || c->imageGroup >= groupCount || c->samplerGroup >= groupCount ||
                c->textureUnit >= static_cast<u32>(contextInfo.maxCombinedTextureImageUnits) ||
                c->aliasCount == 0u || c->aliasCount > 2u) {
                outError = ErrorCode::InvalidArgument;
                NOVA_GL_SET_DIAG(impl, "program descriptor combined sampler mapping out of range");
                return false;
            }
            if (HasStage(c->visibility, ShaderStage::Vertex)) ++vertexUnits;
            if (HasStage(c->visibility, ShaderStage::Fragment)) ++fragmentUnits;
        }
        if (vertexUnits > static_cast<u32>(contextInfo.maxVertexTextureImageUnits) ||
            fragmentUnits > static_cast<u32>(contextInfo.maxTextureImageUnits)) {
            outError = ErrorCode::OutOfCapacity;
            NOVA_GL_SET_DIAG(impl, "program descriptor combined samplers exceed per-stage WebGL2 texture unit limit");
            return false;
        }
        bool usedProgramForInit = false;
        bool claimedSampler[kMaxPipelineSamplers]{};
        for (size_t i = 0; i < pd.combinedSamplers.Size(); ++i) {
            const OwnedPipelineCombinedSamplerMapping* c = pd.combinedSamplers.TryGet(i);
            for (u32 a = 0; a < c->aliasCount; ++a) {
                const StringView aliasName = c->aliases[a].name.View();
                if (aliasName.IsEmpty() || aliasName.Size() >= sizeof(GlSamplerUniform::name) ||
                    aliasName.ContainsEmbeddedNul()) {
                    outError = ErrorCode::InvalidArgument;
                    NOVA_GL_SET_DIAG(impl, "program descriptor combined sampler alias name is invalid");
                    return false;
                }
                if (findReflectedBlock(aliasName) >= 0) {
                    outError = ErrorCode::AlreadyExists;
                    NOVA_GL_SET_DIAG(impl, "program descriptor combined sampler alias collides with uniform block name");
                    return false;
                }
            }
            const bool sameAlias =
                    (c->aliasCount == 2u) && c->aliases[0].name.View().Equals(c->aliases[1].name.View());
            const u32 iterCount = sameAlias ? 1u : c->aliasCount;
            bool boundAny = false;
            for (u32 a = 0; a < iterCount; ++a) {
                const StringView aliasName = c->aliases[a].name.View();
                const bool mayOptimize = sameAlias ? (c->aliases[0].mayOptimize && c->aliases[1].mayOptimize)
                                                   : c->aliases[a].mayOptimize;
                const i32 rs = findReflectedSampler(aliasName);
                if (rs < 0) {
                    if (!mayOptimize) {
                        outError = ErrorCode::InvalidArgument;
                        NOVA_GL_SET_DIAG(impl, "required combined sampler alias not found among reflected WebGL2 samplers");
                        return false;
                    }
                    continue;
                }
                if (claimedSampler[rs]) {
                    outError = ErrorCode::AlreadyExists;
                    NOVA_GL_SET_DIAG(impl, "duplicate combined sampler alias name across program descriptor mappings");
                    return false;
                }
                if (!usedProgramForInit) {
                    ApplyProgram(impl, prog.glProgram);
                    usedProgramForInit = true;
                }
                glUniform1i(prog.samplerUniforms[rs].location, static_cast<GLint>(c->textureUnit));
                ++impl.state.stats.linkTimeUniformBindings;
                prog.samplerUniforms[rs].textureUnit = c->textureUnit;
                claimedSampler[rs] = true;
                boundAny = true;
            }
            if (boundAny) {
                GlBindingPlan::CombinedSamplerSlot slot;
                slot.imageGroup = c->imageGroup;
                slot.imageBinding = c->imageBinding;
                slot.samplerGroup = c->samplerGroup;
                slot.samplerBinding = c->samplerBinding;
                slot.unit = c->textureUnit;
                slot.hasSampler = true;
                prog.bindingPlan.samplers[prog.bindingPlan.samplerCount++] = slot;
            }
        }
        for (u32 rs = 0; rs < prog.samplerUniformCount; ++rs) {
            if (!claimedSampler[rs]) {
                outError = ErrorCode::InvalidArgument;
                NOVA_GL_SET_DIAG(impl, "active reflected WebGL2 sampler uniform is unmapped in program descriptor");
                return false;
            }
        }
        const u32 glErr = DrainGlError();
        if (glErr != 0) {
            outError = ErrorCode::InternalError;
            NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 link-time program binding setup failed", glErr);
            return false;
        }
        return true;
    }

    (void)limits;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Device lifecycle
// ---------------------------------------------------------------------------

WebGL2Device::WebGL2Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                           const WebGL2ContextInfo& contextInfo, int contextHandle, bool defaultDepth,
                           bool defaultStencil) noexcept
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
    m_impl->defaultHasDepth = defaultDepth;
    m_impl->defaultHasStencil = defaultStencil;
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
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "invalid allocator", 0));
    }
    if (desc.canvasSelector.IsEmpty() || desc.canvasSelector.Size() >= 128u ||
        desc.canvasSelector.ContainsEmbeddedNul()) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(StringView("WebGL2 context unavailable: invalid canvas selector"));
        }
        return Result<Unique<WebGL2Device>>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "canvas selector must be nonempty, NUL-terminated and shorter than 128 bytes", 0));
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
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
        char message[256];
        snprintf(message, sizeof(message),
                 "WebGL2 context unavailable: context creation failed for canvas selector '%s'", selector);
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(StringView(message));
        }
#else
        (void)outDiagnostic;
#endif
        return Result<Unique<WebGL2Device>>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 context unavailable", 0));
    }
    if (emscripten_webgl_make_context_current(context) != EMSCRIPTEN_RESULT_SUCCESS) {
        emscripten_webgl_destroy_context(context);
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssignCString(StringView("WebGL2 context unavailable: make current failed"));
        }
#endif
        return Result<Unique<WebGL2Device>>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 context unavailable", 0));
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
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 context probe failed or not a WebGL2 context", 0));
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
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 caps do not satisfy defaults", 0));
    }
    void* memory = allocator.AllocateRaw(sizeof(WebGL2Device), alignof(WebGL2Device));
    if (memory == nullptr) {
        emscripten_webgl_destroy_context(context);
        return Result<Unique<WebGL2Device>>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "WebGL2Device memory allocation failed", 0));
    }
    WebGL2Device* object = ::new (memory) WebGL2Device(allocator, caps, deviceDesc, info, static_cast<int>(context),
                                                       desc.depth, desc.stencil);
    if (!object->IsInitialized() || object->m_impl == nullptr) {
        object->~WebGL2Device();
        (void)allocator.DeallocateRaw(memory, sizeof(WebGL2Device), alignof(WebGL2Device));
        return Result<Unique<WebGL2Device>>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "WebGL2Device partial initialization failed; objects reclaimed", 0));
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

WebGL2ProgramStats WebGL2Device::GetProgramStats() const noexcept {
    return m_impl != nullptr ? m_impl->programStats : WebGL2ProgramStats{};
}

WebGL2SyncStats WebGL2Device::GetSyncStats() const noexcept {
    return m_impl != nullptr ? m_impl->syncStats : WebGL2SyncStats{};
}

void WebGL2Device::InvalidateStateCache() noexcept {
    if (m_impl != nullptr) {
        ResetStateCache(*m_impl, true);
    }
}

void WebGL2Device::SetForceRebind(bool enabled) noexcept {
    if (m_impl != nullptr) {
        m_impl->forceRebind = enabled;
        if (enabled) {
            ResetStateCache(*m_impl, false);
        }
    }
}

bool WebGL2Device::ForceRebindEnabled() const noexcept {
    return m_impl != nullptr && m_impl->forceRebind;
}

#if NOVA_RHI_ENABLE_TEST_HOOKS
void WebGL2Device::SimulateExternalGlStateMutationForTest() noexcept {
    if (m_impl == nullptr || m_impl->contextLost) {
        return;
    }
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindSampler(0, 0);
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
#endif

FormatCapabilities WebGL2Device::GetFormatCapabilities(Format format) const noexcept {
    FormatCapabilities caps;
    GlFormatMapping mapping;
    if (format == Format::Undefined || !MapGlFormat(format, mapping)) {
        caps.status = CapabilityStatus::Unavailable;
        return caps;
    }
    caps.status = CapabilityStatus::Supported;
    caps.sampled = mapping.components > 0;
    caps.linearFilter = caps.sampled && (mapping.coreLinearFilterable || m_contextInfo.hasFloatLinear);
    caps.renderAttachment = mapping.colorRenderable;
    caps.blendable = mapping.colorRenderable && !mapping.depth;
    caps.storage = false;
    caps.copySrc = true;
    caps.copyDst = true;
    caps.vertex = false;
    caps.msaaSampleMask = 0x01;
    return caps;
}

Result<WebGL2DefaultFramebuffer> WebGL2Device::AcquireDefaultFramebuffer() noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<WebGL2DefaultFramebuffer>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady || m_impl->contextLost) {
        return Result<WebGL2DefaultFramebuffer>::Failure(
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "WebGL2 context is unavailable", 0));
    }
    const WebGL2ContextInfo& info = GetContextInfo();
    if (info.drawingBufferWidth == 0 || info.drawingBufferHeight == 0) {
        return Result<WebGL2DefaultFramebuffer>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 drawing buffer has zero dimensions", 0));
    }
    Impl& impl = *m_impl;
    if (impl.hasDefaultFramebuffer) {
        // Update extent in place if the canvas resized.
        if (impl.defaultFramebuffer.width != info.drawingBufferWidth ||
            impl.defaultFramebuffer.height != info.drawingBufferHeight) {
            ErrorCode code = ErrorCode::Ok;
            TextureRecord* colorRec = m_textures.Find(impl.defaultFramebuffer.colorTexture, code);
            if (colorRec != nullptr) {
                colorRec->desc.extent.width = info.drawingBufferWidth;
                colorRec->desc.extent.height = info.drawingBufferHeight;
            }
            GlTextureEntry* colorGl = impl.textures.Find(impl.defaultFramebuffer.colorTexture);
            if (colorGl != nullptr) {
                colorGl->width = info.drawingBufferWidth;
                colorGl->height = info.drawingBufferHeight;
            }
            if (impl.defaultFramebuffer.depthTexture.IsValid()) {
                TextureRecord* depthRec = m_textures.Find(impl.defaultFramebuffer.depthTexture, code);
                if (depthRec != nullptr) {
                    depthRec->desc.extent.width = info.drawingBufferWidth;
                    depthRec->desc.extent.height = info.drawingBufferHeight;
                }
                GlTextureEntry* depthGl = impl.textures.Find(impl.defaultFramebuffer.depthTexture);
                if (depthGl != nullptr) {
                    depthGl->width = info.drawingBufferWidth;
                    depthGl->height = info.drawingBufferHeight;
                }
            }
            impl.defaultFramebuffer.width = info.drawingBufferWidth;
            impl.defaultFramebuffer.height = info.drawingBufferHeight;
        }
        return Result<WebGL2DefaultFramebuffer>::Success(impl.defaultFramebuffer);
    }

    TextureDesc colorDesc;
    colorDesc.label = StringView("WebGL2.DefaultFramebuffer.Color");
    colorDesc.dimension = TextureDimension::Dim2D;
    colorDesc.format = Format::RGBA8Unorm;
    colorDesc.extent = Extent3D{info.drawingBufferWidth, info.drawingBufferHeight, 1u};
    colorDesc.mipLevels = 1u;
    colorDesc.arrayLayers = 1u;
    colorDesc.sampleCount = 1u;
    colorDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Present;
    Result<TextureHandle> colorTexRes = DeviceBase::CreateTexture(colorDesc);
    if (colorTexRes.IsErr()) {
        return Result<WebGL2DefaultFramebuffer>::Failure(colorTexRes.GetError());
    }
    const TextureHandle colorTex = colorTexRes.Value();
    u64 colorBackendId = 0;
    ErrorCode idCode = ErrorCode::Ok;
    if (!m_textures.GetBackendId(colorTex, colorBackendId, idCode)) {
        (void)DeviceBase::DestroyTexture(colorTex);
        return Result<WebGL2DefaultFramebuffer>::Failure(
                NOVA_GL_ERROR(idCode, "default framebuffer color backendId missing", 0));
    }
    GlTextureEntry colorEntry;
    colorEntry.handleRaw = colorTex.value;
    colorEntry.backendId = colorBackendId;
    colorEntry.glTexture = 0;
    colorEntry.glTarget = static_cast<u32>(GL_TEXTURE_2D);
    colorEntry.width = info.drawingBufferWidth;
    colorEntry.height = info.drawingBufferHeight;
    colorEntry.depth = 1u;
    colorEntry.arrayLayers = 1u;
    colorEntry.mipLevels = 1u;
    colorEntry.bytesPerPixel = 4u;
    colorEntry.rhiFormat = Format::RGBA8Unorm;
    colorEntry.colorRenderable = true;
    colorEntry.isDefaultFramebuffer = true;
    colorEntry.storedTopRowFirst = false;
    if (impl.textures.Insert(colorTex, colorBackendId, static_cast<GlTextureEntry&&>(colorEntry)).IsErr()) {
        (void)DeviceBase::DestroyTexture(colorTex);
        return Result<WebGL2DefaultFramebuffer>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "default framebuffer color backend index insert failed", 0));
    }
    TextureViewDesc colorViewDesc;
    colorViewDesc.label = StringView("WebGL2.DefaultFramebuffer.ColorView");
    colorViewDesc.viewType = TextureViewType::Default;
    colorViewDesc.range.aspect = TextureAspect::Color;
    Result<TextureViewHandle> colorViewRes = DeviceBase::CreateTextureView(colorTex, colorViewDesc);
    if (colorViewRes.IsErr()) {
        (void)DeviceBase::DestroyTexture(colorTex);
        return Result<WebGL2DefaultFramebuffer>::Failure(colorViewRes.GetError());
    }

    WebGL2DefaultFramebuffer fb;
    fb.colorTexture = colorTex;
    fb.colorView = colorViewRes.Value();
    fb.width = info.drawingBufferWidth;
    fb.height = info.drawingBufferHeight;
    fb.hasDepth = impl.defaultHasDepth;
    fb.hasStencil = impl.defaultHasStencil;

    if (impl.defaultHasDepth || impl.defaultHasStencil) {
        TextureDesc depthDesc;
        depthDesc.label = StringView("WebGL2.DefaultFramebuffer.DepthStencil");
        depthDesc.dimension = TextureDimension::Dim2D;
        depthDesc.format = impl.defaultHasStencil ? Format::D24UnormS8Uint : Format::D32Float;
        depthDesc.extent = Extent3D{info.drawingBufferWidth, info.drawingBufferHeight, 1u};
        depthDesc.mipLevels = 1u;
        depthDesc.arrayLayers = 1u;
        depthDesc.sampleCount = 1u;
        depthDesc.usage = TextureUsage::DepthStencilAttachment;
        Result<TextureHandle> depthTexRes = DeviceBase::CreateTexture(depthDesc);
        if (depthTexRes.IsErr()) {
            (void)DeviceBase::DestroyTextureView(fb.colorView);
            (void)DeviceBase::DestroyTexture(fb.colorTexture);
            return Result<WebGL2DefaultFramebuffer>::Failure(depthTexRes.GetError());
        }
        const TextureHandle depthTex = depthTexRes.Value();
        u64 depthBackendId = 0;
        if (!m_textures.GetBackendId(depthTex, depthBackendId, idCode)) {
            (void)DeviceBase::DestroyTexture(depthTex);
            (void)DeviceBase::DestroyTextureView(fb.colorView);
            (void)DeviceBase::DestroyTexture(fb.colorTexture);
            return Result<WebGL2DefaultFramebuffer>::Failure(
                    NOVA_GL_ERROR(idCode, "default framebuffer depth backendId missing", 0));
        }
        GlTextureEntry depthEntry;
        depthEntry.handleRaw = depthTex.value;
        depthEntry.backendId = depthBackendId;
        depthEntry.glTexture = 0;
        depthEntry.glTarget = static_cast<u32>(GL_TEXTURE_2D);
        depthEntry.width = info.drawingBufferWidth;
        depthEntry.height = info.drawingBufferHeight;
        depthEntry.depth = 1u;
        depthEntry.arrayLayers = 1u;
        depthEntry.mipLevels = 1u;
        depthEntry.rhiFormat = depthDesc.format;
        depthEntry.isDepth = true;
        depthEntry.isStencil = impl.defaultHasStencil;
        depthEntry.colorRenderable = true;
        depthEntry.isDefaultFramebuffer = true;
        depthEntry.storedTopRowFirst = false;
        if (impl.textures.Insert(depthTex, depthBackendId, static_cast<GlTextureEntry&&>(depthEntry)).IsErr()) {
            (void)DeviceBase::DestroyTexture(depthTex);
            (void)DeviceBase::DestroyTextureView(fb.colorView);
            (void)DeviceBase::DestroyTexture(fb.colorTexture);
            return Result<WebGL2DefaultFramebuffer>::Failure(
                    NOVA_GL_ERROR(ErrorCode::OutOfMemory, "default framebuffer depth backend index insert failed", 0));
        }
        TextureViewDesc depthViewDesc;
        depthViewDesc.label = StringView("WebGL2.DefaultFramebuffer.DepthStencilView");
        depthViewDesc.viewType = TextureViewType::Default;
        depthViewDesc.range.aspect = impl.defaultHasStencil ? TextureAspect::All : TextureAspect::Depth;
        Result<TextureViewHandle> depthViewRes = DeviceBase::CreateTextureView(depthTex, depthViewDesc);
        if (depthViewRes.IsErr()) {
            (void)DeviceBase::DestroyTexture(depthTex);
            (void)DeviceBase::DestroyTextureView(fb.colorView);
            (void)DeviceBase::DestroyTexture(fb.colorTexture);
            return Result<WebGL2DefaultFramebuffer>::Failure(depthViewRes.GetError());
        }
        fb.depthTexture = depthTex;
        fb.depthView = depthViewRes.Value();
    }

    impl.defaultFramebuffer = fb;
    impl.hasDefaultFramebuffer = true;
    return Result<WebGL2DefaultFramebuffer>::Success(fb);
}

Result<void> WebGL2Device::ReleaseDefaultFramebuffer() noexcept {
    if (m_impl == nullptr || !m_impl->hasDefaultFramebuffer) {
        return Result<void>::Success();
    }
    WebGL2DefaultFramebuffer fb = m_impl->defaultFramebuffer;
    m_impl->hasDefaultFramebuffer = false;
    m_impl->defaultFramebuffer = WebGL2DefaultFramebuffer{};
    if (IsLost() || m_impl->contextLost) {
        return Result<void>::Success();
    }
    if (fb.depthView.IsValid()) (void)DeviceBase::DestroyTextureView(fb.depthView);
    if (fb.depthTexture.IsValid()) (void)DeviceBase::DestroyTexture(fb.depthTexture);
    if (fb.colorView.IsValid()) (void)DeviceBase::DestroyTextureView(fb.colorView);
    if (fb.colorTexture.IsValid()) (void)DeviceBase::DestroyTexture(fb.colorTexture);
    return Result<void>::Success();
}

bool WebGL2Device::IsDefaultFramebufferView(TextureViewHandle view) const noexcept {
    if (m_impl == nullptr || !m_impl->hasDefaultFramebuffer || !view.IsValid()) {
        return false;
    }
    return view == m_impl->defaultFramebuffer.colorView || view == m_impl->defaultFramebuffer.depthView;
}

Result<void> WebGL2Device::GenerateMipmaps(TextureHandle texture) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    Impl& impl = *m_impl;
    const Result<NormalizedTextureDesc> desc = GetTextureDesc(texture);
    if (desc.IsErr()) {
        return Result<void>::Failure(desc.GetError());
    }
    GlTextureEntry* entry = impl.textures.Find(texture);
    if (entry == nullptr || entry->isDefaultFramebuffer || entry->glTexture == 0) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidHandle, "texture has no WebGL2 object", 0));
    }
    if (entry->isDepth || !entry->colorRenderable) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 glGenerateMipmap requires a color-renderable texture format", 0));
    }
    if (entry->mipLevels <= 1u) {
        return Result<void>::Success();
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(static_cast<GLenum>(entry->glTarget), static_cast<GLuint>(entry->glTexture));
    InvalidateTextureUnitCache(impl, 0);
    if (entry->glBaseLevel != 0u) {
        glTexParameteri(static_cast<GLenum>(entry->glTarget), GL_TEXTURE_BASE_LEVEL, 0);
        entry->glBaseLevel = 0u;
    }
    if (entry->glMaxLevel != entry->mipLevels - 1u) {
        glTexParameteri(static_cast<GLenum>(entry->glTarget), GL_TEXTURE_MAX_LEVEL,
                        static_cast<GLint>(entry->mipLevels - 1u));
        entry->glMaxLevel = entry->mipLevels - 1u;
    }
    glGenerateMipmap(static_cast<GLenum>(entry->glTarget));
    const u32 error = DrainGlError();
    if (error != 0) {
        NOVA_GL_SET_DIAG_ERR(impl, "WebGL2 glGenerateMipmap failed", error);
        return Result<void>::Failure(
                NOVA_GL_DIAG_ERROR(impl, ErrorCode::InternalError, 0));
    }
    return Result<void>::Success();
}

Result<BufferHandle> WebGL2Device::CreateBuffer(const BufferDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BufferHandle>::Failure(operational.GetError());
    }
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<BufferHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    const bool isIndex = HasUsage(desc.usage, BufferUsage::Index);
    if (isIndex && HasUsage(desc.usage, BufferUsage::Vertex | BufferUsage::Uniform | BufferUsage::Storage |
                                       BufferUsage::Indirect | BufferUsage::AccelerationStructure)) {
        return Result<BufferHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 requires a dedicated index buffer", 0));
    }
    Result<BufferHandle> created = DeviceBase::CreateBuffer(desc);
    if (created.IsErr()) {
        return created;
    }
    const BufferHandle handle = created.Value();
    ErrorCode code = ErrorCode::Ok;
    const BufferRecord* record = m_buffers.Find(handle, code);
    u64 backendId = 0;
    if (record == nullptr || !m_buffers.GetBackendId(handle, backendId, code)) {
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                NOVA_GL_ERROR(code, "buffer record unavailable after creation", 0));
    }
    if (record->desc.size > 0x7FFFFFFFull) {
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfCapacity, "buffer size exceeds WebGL2 32-bit GLsizeiptr range", 0));
    }
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    if (buffer == 0) {
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::InternalError, "glGenBuffers failed", 0));
    }
    // WebGL fixes the buffer class on first bind. Temporarily unbind any cached VAO
    // before touching GL_ELEMENT_ARRAY_BUFFER so cached VAO bindings stay untouched
    // with zero blocking glGetIntegerv query.
    const GLenum target = isIndex ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
    const u32 previousVao = m_impl->boundVao;
    if (isIndex && previousVao != 0) {
        glBindVertexArray(0);
    }
    glBindBuffer(target, buffer);
    const GLenum usage = (HasUsage(record->desc.usage, BufferUsage::CopyDst) ||
                          HasUsage(record->desc.usage, BufferUsage::MapWrite))
                                 ? static_cast<GLenum>(GL_DYNAMIC_DRAW)
                                 : static_cast<GLenum>(GL_STATIC_DRAW);
    glBufferData(target, static_cast<GLsizeiptr>(record->desc.size), nullptr, usage);
    glBindBuffer(target, 0);
    if (isIndex && previousVao != 0) {
        glBindVertexArray(static_cast<GLuint>(previousVao));
    }
    const u32 error = DrainGlError();
    if (error != 0) {
        glDeleteBuffers(1, &buffer);
        (void)DeviceBase::DestroyBuffer(handle);
        NOVA_GL_SET_DIAG_ERR(*m_impl, "WebGL2 buffer allocation failed", error);
        return Result<BufferHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
    }
    GlBufferEntry entry;
    entry.handleRaw = handle.value;
    entry.backendId = backendId;
    entry.glBuffer = static_cast<u32>(buffer);
    entry.size = record->desc.size;
    entry.isIndexBuffer = isIndex;
    if (m_impl->buffers.Insert(handle, backendId, static_cast<GlBufferEntry&&>(entry)).IsErr()) {
        glDeleteBuffers(1, &buffer);
        (void)DeviceBase::DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "buffer tracking allocation failed", 0));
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    GlFormatMapping mapping;
    if (!MapGlFormat(desc.format, mapping)) {
        NOVA_GL_SET_DIAG(*m_impl, "texture format is unavailable in the WebGL2 backend");
        return Result<TextureHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::UnsupportedPlatform, 0));
    }
    if (desc.dimension == TextureDimension::Dim1D) {
        return Result<TextureHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 has no 1D textures", 0));
    }
    if (desc.sampleCount != 1) {
        return Result<TextureHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 texture objects support sampleCount=1 only", 0));
    }
    Result<TextureHandle> created = DeviceBase::CreateTexture(desc);
    if (created.IsErr()) {
        return created;
    }
    const TextureHandle handle = created.Value();
    ErrorCode code = ErrorCode::Ok;
    const TextureRecord* record = m_textures.Find(handle, code);
    u64 backendId = 0;
    if (record == nullptr || !m_textures.GetBackendId(handle, backendId, code)) {
        (void)DeviceBase::DestroyTexture(handle);
        return Result<TextureHandle>::Failure(
                NOVA_GL_ERROR(code, "texture record unavailable after creation", 0));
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
                NOVA_GL_ERROR(ErrorCode::InternalError, "glGenTextures failed", 0));
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(target, texture);
    InvalidateTextureUnitCache(*m_impl, 0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(normalized.mipLevels - 1u));
    for (u32 level = 0; level < normalized.mipLevels; ++level) {
        Extent3D mipExtent;
        if (ComputeMipExtent(normalized, level, mipExtent).IsErr()) {
            glDeleteTextures(1, &texture);
            (void)DeviceBase::DestroyTexture(handle);
            return Result<TextureHandle>::Failure(
                    NOVA_GL_ERROR(ErrorCode::InvalidArgument, "invalid mip extent", 0));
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
            NOVA_GL_SET_DIAG_ERR(*m_impl, "WebGL2 texture allocation failed", error);
            return Result<TextureHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
        }
    }
    GlTextureEntry entry;
    entry.handleRaw = handle.value;
    entry.backendId = backendId;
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
    entry.glBaseLevel = 0u;
    entry.glMaxLevel = normalized.mipLevels - 1u;
    entry.bytesPerPixel = mapping.bytesPerPixel;
    entry.rhiFormat = normalized.format;
    entry.isDepth = mapping.depth;
    entry.isStencil = mapping.stencil;
    entry.colorRenderable = mapping.colorRenderable && !mapping.depth;
    entry.isDefaultFramebuffer = false;
    entry.storedTopRowFirst = true;
    if (m_impl->textures.Insert(handle, backendId, static_cast<GlTextureEntry&&>(entry)).IsErr()) {
        glDeleteTextures(1, &texture);
        (void)DeviceBase::DestroyTexture(handle);
        return Result<TextureHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "texture tracking allocation failed", 0));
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    Result<SamplerHandle> created = DeviceBase::CreateSampler(desc);
    if (created.IsErr()) {
        return created;
    }
    const SamplerHandle handle = created.Value();
    if (m_impl->samplers.Find(handle) != nullptr) {
        return created;
    }
    ErrorCode code = ErrorCode::Ok;
    const SamplerRecord* record = m_samplers.Find(handle, code);
    u64 backendId = 0;
    if (record == nullptr || !m_samplers.GetBackendId(handle, backendId, code)) {
        return Result<SamplerHandle>::Failure(
                NOVA_GL_ERROR(code, "sampler record unavailable after creation", 0));
    }
    GLuint sampler = 0;
    glGenSamplers(1, &sampler);
    if (sampler == 0) {
        (void)DeviceBase::DestroySampler(handle);
        return Result<SamplerHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::InternalError, "glGenSamplers failed", 0));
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
        NOVA_GL_SET_DIAG_ERR(*m_impl, "WebGL2 sampler creation failed", error);
        return Result<SamplerHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InternalError, 0));
    }
    GlSamplerEntry entry;
    entry.handleRaw = handle.value;
    entry.backendId = backendId;
    entry.glSampler = static_cast<u32>(sampler);
    if (m_impl->samplers.Insert(handle, backendId, static_cast<GlSamplerEntry&&>(entry)).IsErr()) {
        glDeleteSamplers(1, &sampler);
        (void)DeviceBase::DestroySampler(handle);
        return Result<SamplerHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "sampler tracking allocation failed", 0));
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    if (desc.stage == ShaderStage::Compute) {
        return Result<ShaderModuleHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 compute shaders unavailable", 0));
    }
    Result<ShaderModuleHandle> created = DeviceBase::CreateShaderModule(desc);
    if (created.IsErr()) {
        return created;
    }
    const ShaderModuleHandle handle = created.Value();
    ErrorCode code = ErrorCode::Ok;
    const ShaderRecord* record = m_shaders.Find(handle, code);
    u64 backendId = 0;
    if (record == nullptr || !m_shaders.GetBackendId(handle, backendId, code)) {
        (void)DeviceBase::DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(
                NOVA_GL_ERROR(code, "shader record unavailable after creation", 0));
    }
    u32 glShader = 0;
    if (!CompileGlShader(glShader, record->desc.source.View(), desc.stage, *m_impl)) {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
        const u32 position = 0u;
#else
        const u32 position = FindFirstGlslLine(m_impl->lastDiagnostic.View().Data() == nullptr
                                                      ? ""
                                                      : m_impl->lastDiagnostic.View().Data());
#endif
        (void)DeviceBase::DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::CompileFailed, position));
    }
    GlShaderEntry entry;
    entry.handleRaw = handle.value;
    entry.backendId = backendId;
    entry.glShader = glShader;
    entry.stage = desc.stage;
    if (m_impl->shaders.Insert(handle, backendId, static_cast<GlShaderEntry&&>(entry)).IsErr()) {
        glDeleteShader(static_cast<GLuint>(glShader));
        (void)DeviceBase::DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "shader tracking allocation failed", 0));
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    Result<RenderPipelineHandle> created = DeviceBase::CreateRenderPipeline(desc);
    if (created.IsErr()) {
        return created;
    }
    const RenderPipelineHandle handle = created.Value();
    GlShaderEntry* vs = m_impl->shaders.Find(desc.vertexShader);
    GlShaderEntry* fs = m_impl->shaders.Find(desc.fragmentShader);
    if (vs == nullptr || fs == nullptr) {
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "shader module was not compiled", 0));
    }
    ErrorCode code = ErrorCode::Ok;
    const ShaderRecord* vsRecord = m_shaders.Find(desc.vertexShader, code);
    const ShaderRecord* fsRecord = m_shaders.Find(desc.fragmentShader, code);
    const RenderPipelineRecord* pipelineRecord = m_pipelines.Find(handle, code);
    const PipelineLayoutRecord* layoutRecord =
            pipelineRecord != nullptr ? m_pipelineLayouts.Find(pipelineRecord->info.layout, code) : nullptr;
    u64 backendId = 0;
    if (vsRecord == nullptr || fsRecord == nullptr || pipelineRecord == nullptr || layoutRecord == nullptr ||
        !m_pipelines.GetBackendId(handle, backendId, code)) {
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidHandle, "pipeline records missing", 0));
    }

    const RenderPipelineInfo& info = pipelineRecord->info;
    const PipelineOutputOrientation orientation =
            info.hasProgramDesc ? info.programDesc.outputOrientation : PipelineOutputOrientation::Direct;
    const Digest256 mappingDigest = info.hasProgramDesc ? info.programDesc.mappingDigest : Digest256{};
    const u64 programDescHash = info.hasProgramDesc ? HashOwnedProgramDesc(info.programDesc) : 0ull;

    // Check shared GL program cache: PSOs with identical VS/FS, layout, orientation, and mapping
    // share one linked GL program (e.g., 4 PSOs with 2 blend modes -> 2 GL links).
    GlProgramEntry* sharedProg = nullptr;
    for (size_t i = 0; i < m_impl->programs.Size(); ++i) {
        GlProgramEntry* cand = m_impl->programs.TryGet(i);
        if (cand != nullptr && cand->vsHandleRaw == desc.vertexShader.value &&
            cand->fsHandleRaw == desc.fragmentShader.value && cand->layoutHash == layoutRecord->hash &&
            cand->hasProgramDesc == info.hasProgramDesc && cand->outputOrientation == orientation &&
            cand->programDescHash == programDescHash && cand->mappingDigest == mappingDigest) {
            sharedProg = cand;
            break;
        }
    }

    u64 programId = 0;
    u32 glProgram = 0;
    if (sharedProg != nullptr) {
        ++sharedProg->refCount;
        programId = sharedProg->programId;
        glProgram = sharedProg->glProgram;
        ++m_impl->programStats.programCacheHits;
    } else {
        if (!LinkGlProgram(glProgram, vs->glShader, fs->glShader, *m_impl, vsRecord->desc.source.View(),
                           fsRecord->desc.source.View())) {
            (void)DeviceBase::DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::CompileFailed, 0));
        }
        ScopedProgramScratch progScratch(m_allocator);
        if (progScratch.ptr == nullptr) {
            DeleteGlProgramSafe(*m_impl, glProgram);
            (void)DeviceBase::DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(
                    NOVA_GL_ERROR(ErrorCode::OutOfMemory, "program scratch allocation failed", 0));
        }
        GlProgramEntry& progEntry = *progScratch.ptr;
        progEntry.programId = ++m_impl->nextProgramId;
        progEntry.vsHandleRaw = desc.vertexShader.value;
        progEntry.fsHandleRaw = desc.fragmentShader.value;
        progEntry.layoutHash = layoutRecord->hash;
        progEntry.glProgram = glProgram;
        progEntry.refCount = 1u;
        progEntry.hasProgramDesc = info.hasProgramDesc;
        progEntry.outputOrientation = orientation;
        progEntry.mappingDigest = mappingDigest;
        progEntry.programDescHash = programDescHash;
        if (!ReflectProgram(*m_impl, progEntry, glProgram)) {
            DeleteGlProgramSafe(*m_impl, glProgram);
            (void)DeviceBase::DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
        }

        if (info.hasProgramDesc) {
            ErrorCode bindErr = ErrorCode::Ok;
            if (!BuildAndBindProgramPlan(*m_impl, m_contextInfo, m_caps.limits, info, info.layout, *this, progEntry,
                                         bindErr)) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, bindErr, 0));
            }
        } else {
            // Legacy omitted programDesc: derive deterministic binding plan from PipelineLayout
            // with strict same-group 1:1 tex/sampler pairing and dense unit assignment.
            progEntry.bindingPlan.groupCount = static_cast<u32>(layoutRecord->layouts.Size());
            if (progEntry.bindingPlan.groupCount > 4u) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG(*m_impl, "pipeline layout exposes more than four bind groups");
                return Result<RenderPipelineHandle>::Failure(
                        NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
            }
            struct LegacyTex {
                u32 group = 0;
                u32 binding = 0;
                u32 unit = 0;
            };
            struct LegacySamp {
                u32 group = 0;
                u32 binding = 0;
            };
            LegacyTex legacyTex[kMaxPipelineSamplers]{};
            LegacySamp legacySamp[kMaxPipelineSamplers]{};
            u32 texCount = 0;
            u32 sampCount = 0;
            u32 uboCount = 0;
            for (size_t g = 0; g < layoutRecord->layouts.Size(); ++g) {
                const BindGroupLayoutHandle bgHandle = *layoutRecord->layouts.TryGet(g);
                progEntry.bindingPlan.groupLayouts[g] = bgHandle;
                ErrorCode bgCode = ErrorCode::Ok;
                const BindGroupLayoutRecord* bgLayout = m_bindGroupLayouts.Find(bgHandle, bgCode);
                if (bgLayout == nullptr) {
                    DeleteGlProgramSafe(*m_impl, glProgram);
                    (void)DeviceBase::DestroyRenderPipeline(handle);
                    NOVA_GL_SET_DIAG(*m_impl, "bind group layout record is invalid");
                    return Result<RenderPipelineHandle>::Failure(
                            NOVA_GL_DIAG_ERROR(*m_impl, bgCode, 0));
                }
                u32 groupTexCount = 0;
                u32 groupSampCount = 0;
                for (size_t i = 0; i < bgLayout->remap.bindings.Size(); ++i) {
                    const RemapBinding* remapBinding = bgLayout->remap.bindings.TryGet(i);
                    if (remapBinding == nullptr) {
                        continue;
                    }
                    if (remapBinding->type == BindingType::UniformBuffer) {
                        if (remapBinding->count != 1u) {
                            DeleteGlProgramSafe(*m_impl, glProgram);
                            (void)DeviceBase::DestroyRenderPipeline(handle);
                            NOVA_GL_SET_DIAG(*m_impl, "WebGL2 backend does not support uniform buffer arrays");
                            return Result<RenderPipelineHandle>::Failure(
                                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::UnsupportedPlatform, 0));
                        }
                        if (uboCount >= kMaxPipelineBlocks) {
                            DeleteGlProgramSafe(*m_impl, glProgram);
                            (void)DeviceBase::DestroyRenderPipeline(handle);
                            NOVA_GL_SET_DIAG(*m_impl, "uniform buffer binding table overflow");
                            return Result<RenderPipelineHandle>::Failure(
                                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
                        }
                        GlBindingPlan::UboSlot uboSlot;
                        uboSlot.group = static_cast<u32>(g);
                        uboSlot.binding = remapBinding->binding;
                        uboSlot.blockPoint = uboCount;
                        uboSlot.minByteSize = 0;
                        progEntry.bindingPlan.ubos[uboCount] = uboSlot;
                        ++uboCount;
                    } else if (remapBinding->type == BindingType::SampledTexture) {
                        if (remapBinding->count != 1u) {
                            DeleteGlProgramSafe(*m_impl, glProgram);
                            (void)DeviceBase::DestroyRenderPipeline(handle);
                            NOVA_GL_SET_DIAG(*m_impl, "WebGL2 backend does not support sampled texture arrays");
                            return Result<RenderPipelineHandle>::Failure(
                                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::UnsupportedPlatform, 0));
                        }
                        const u32 unit = texCount;
                        if (unit >= static_cast<u32>(m_contextInfo.maxCombinedTextureImageUnits) ||
                            texCount >= kMaxPipelineSamplers) {
                            DeleteGlProgramSafe(*m_impl, glProgram);
                            (void)DeviceBase::DestroyRenderPipeline(handle);
                            NOVA_GL_SET_DIAG(*m_impl, "sampled texture unit exceeds probed WebGL2 limit");
                            return Result<RenderPipelineHandle>::Failure(
                                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
                        }
                        legacyTex[texCount].group = static_cast<u32>(g);
                        legacyTex[texCount].binding = remapBinding->binding;
                        legacyTex[texCount].unit = unit;
                        ++texCount;
                        ++groupTexCount;
                    } else if (remapBinding->type == BindingType::Sampler) {
                        if (remapBinding->count != 1u) {
                            DeleteGlProgramSafe(*m_impl, glProgram);
                            (void)DeviceBase::DestroyRenderPipeline(handle);
                            NOVA_GL_SET_DIAG(*m_impl, "WebGL2 backend does not support sampler arrays");
                            return Result<RenderPipelineHandle>::Failure(
                                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::UnsupportedPlatform, 0));
                        }
                        if (sampCount >= kMaxPipelineSamplers) {
                            DeleteGlProgramSafe(*m_impl, glProgram);
                            (void)DeviceBase::DestroyRenderPipeline(handle);
                            NOVA_GL_SET_DIAG(*m_impl, "sampler binding table overflow");
                            return Result<RenderPipelineHandle>::Failure(
                                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
                        }
                        legacySamp[sampCount].group = static_cast<u32>(g);
                        legacySamp[sampCount].binding = remapBinding->binding;
                        ++sampCount;
                        ++groupSampCount;
                    } else {
                        DeleteGlProgramSafe(*m_impl, glProgram);
                        (void)DeviceBase::DestroyRenderPipeline(handle);
                        NOVA_GL_SET_DIAG(*m_impl, "binding type is unavailable in the WebGL2 Tier0 backend");
                        return Result<RenderPipelineHandle>::Failure(
                                NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::UnsupportedPlatform, 0));
                    }
                }
                if (groupSampCount != groupTexCount) {
                    DeleteGlProgramSafe(*m_impl, glProgram);
                    (void)DeviceBase::DestroyRenderPipeline(handle);
                    NOVA_GL_SET_DIAG(*m_impl,
                            "legacy pipeline without programDesc requires matching texture and sampler counts per bind group");
                    return Result<RenderPipelineHandle>::Failure(
                            NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidState, 0));
                }
            }
            if (progEntry.blockCount > uboCount ||
                uboCount > static_cast<u32>(m_contextInfo.maxUniformBufferBindings)) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG(*m_impl, "pipeline active uniform blocks exceed layout UniformBuffer bindings");
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidArgument, 0));
            }
            if (uboCount > 1u && progEntry.blockCount != uboCount) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG(*m_impl, "multi-UBO pipeline with inactive uniform blocks requires explicit PipelineProgramDesc");
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidState, 0));
            }
            if (texCount > static_cast<u32>(m_contextInfo.maxTextureImageUnits) ||
                texCount > m_caps.limits.maxSampledTexturesPerShaderStage) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG(*m_impl, "sampled texture count exceeds probed per-stage WebGL2 texture unit limit");
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::OutOfCapacity, 0));
            }
            if (sampCount != texCount) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG(*m_impl, "legacy pipeline without programDesc requires equal texture and sampler counts");
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidState, 0));
            }
            if (progEntry.samplerUniformCount > texCount ||
                (texCount > 1u && progEntry.samplerUniformCount != texCount)) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG(*m_impl,
                        "multi-sampler pipeline active sampler count mismatches layout; provide explicit PipelineProgramDesc");
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidState, 0));
            }
            progEntry.bindingPlan.uboCount = uboCount;
            for (u32 i = 0; i < progEntry.blockCount; ++i) {
                progEntry.blocks[i].glBindingPoint = i;
                progEntry.bindingPlan.ubos[i].minByteSize = progEntry.blocks[i].dataSize;
                glUniformBlockBinding(static_cast<GLuint>(glProgram), progEntry.blocks[i].index, i);
                ++m_impl->state.stats.linkTimeUniformBindings;
            }
            progEntry.bindingPlan.samplerCount = texCount;
            for (u32 i = 0; i < texCount; ++i) {
                GlBindingPlan::CombinedSamplerSlot& slot = progEntry.bindingPlan.samplers[i];
                slot.imageGroup = legacyTex[i].group;
                slot.imageBinding = legacyTex[i].binding;
                slot.unit = legacyTex[i].unit;
                slot.hasSampler = i < sampCount;
                if (slot.hasSampler) {
                    slot.samplerGroup = legacySamp[i].group;
                    slot.samplerBinding = legacySamp[i].binding;
                }
            }
            if (progEntry.samplerUniformCount > 0u) {
                ApplyProgram(*m_impl, glProgram);
                for (u32 i = 0; i < progEntry.samplerUniformCount; ++i) {
                    progEntry.samplerUniforms[i].textureUnit = legacyTex[i].unit;
                    glUniform1i(progEntry.samplerUniforms[i].location, static_cast<GLint>(legacyTex[i].unit));
                    ++m_impl->state.stats.linkTimeUniformBindings;
                }
            }
            const u32 linkBindErr = DrainGlError();
            if (linkBindErr != 0) {
                DeleteGlProgramSafe(*m_impl, glProgram);
                (void)DeviceBase::DestroyRenderPipeline(handle);
                NOVA_GL_SET_DIAG_ERR(*m_impl, "WebGL2 link-time uniform binding failed", linkBindErr);
                return Result<RenderPipelineHandle>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InternalError, 0));
            }
        }

        if (!PushBack(m_impl->programs, progEntry)) {
            DeleteGlProgramSafe(*m_impl, glProgram);
            (void)DeviceBase::DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(
                    NOVA_GL_ERROR(ErrorCode::OutOfMemory, "program table allocation failed", 0));
        }
        ++m_impl->programStats.programsLinked;
        m_impl->programStats.livePrograms = m_impl->programs.Size();
        programId = progEntry.programId;
    }

    GlPipelineEntry entry;
    entry.handleRaw = handle.value;
    entry.backendId = backendId;
    entry.programId = programId;
    entry.glProgram = glProgram;
    entry.topology = MapTopologyToGlImpl(desc.primitive.topology);
    entry.cullMode = static_cast<u8>(desc.primitive.cullMode);
    entry.frontFace = static_cast<u8>(desc.primitive.frontFace);
    entry.depthStencil = desc.depthStencil;
    entry.hasProgramDesc = info.hasProgramDesc;
    entry.outputOrientation = orientation;
    if (desc.colorTargets.Size() > 0) {
        const ColorTargetState& target = desc.colorTargets[0];
        entry.blend = target.blend;
        entry.writeMask = target.writeMask;
    } else {
        entry.writeMask = 0x0F;
    }
    if (m_impl->pipelines.Insert(handle, backendId, static_cast<GlPipelineEntry&&>(entry)).IsErr()) {
        ReleaseProgramRef(*m_impl, programId);
        (void)DeviceBase::DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "pipeline tracking allocation failed", 0));
    }
    return created;
}

Result<SwapchainHandle> WebGL2Device::CreateSwapchain(const SwapchainDesc& desc) {
    (void)desc;
    return Result<SwapchainHandle>::Failure(
            NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2 backend renders to the canvas default framebuffer; use AcquireDefaultFramebuffer()", 0));
}

Result<void> WebGL2Device::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) {
    if (m_impl == nullptr || !m_impl->runtimeReady) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    // Skip DeviceBase::WriteBuffer's CPU UploadRing copy; validate and track directly.
    Result<void> baseResult = ValidateAndTrackDirectBufferWrite(buffer, offset, data.Size());
    if (baseResult.IsErr()) {
        return baseResult;
    }
    if (data.Size() == 0) {
        return Result<void>::Success();
    }
    if (data.Data() == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidArgument, "WriteBuffer data pointer is null", 0));
    }
    if (offset > 0x7FFFFFFFull || data.Size() > 0x7FFFFFFFull - offset) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfCapacity, "WriteBuffer range exceeds WebGL2 32-bit GLintptr/GLsizeiptr range", 0));
    }
    GlBufferEntry* entry = m_impl->buffers.Find(buffer);
    if (entry == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidHandle, "WebGL2 buffer mapping missing", 0));
    }
    const GLenum target = entry->isIndexBuffer ? GL_ELEMENT_ARRAY_BUFFER : GL_COPY_WRITE_BUFFER;
    const u32 prevVao = m_impl->boundVao;
    if (entry->isIndexBuffer && prevVao != 0u) {
        glBindVertexArray(0);
    }
    glBindBuffer(target, static_cast<GLuint>(entry->glBuffer));
    glBufferSubData(target, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.Size()), data.Data());
    glBindBuffer(target, 0);
    if (entry->isIndexBuffer && prevVao != 0u) {
        glBindVertexArray(static_cast<GLuint>(prevVao));
    }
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
                NOVA_GL_SET_DIAG_ERR(*m_impl, "WebGL2 context lost during buffer sub-upload", error);
                return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::DeviceLost, 0));
            }
            NOVA_GL_SET_DIAG_ERR(*m_impl, "WebGL2 buffer sub-upload failed", error);
            return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InternalError, 0));
        }
    }
    return Result<void>::Success();
}

void WebGL2Device::OnBackendRetire(ResourceKind kind, u64 handleRaw, u64 backendId,
                                   SubmissionToken retireAfter) noexcept {
    (void)retireAfter;
    if (m_impl == nullptr || m_impl->contextLost) {
        return;
    }
    // Detach retired native object out of its reusable logical slot into the
    // backendId-keyed retired hash table BEFORE any new resource can reuse the slot.
    switch (kind) {
        case ResourceKind::Buffer:
            (void)m_impl->buffers.DetachToRetired(BufferHandle(handleRaw), backendId);
            break;
        case ResourceKind::Texture:
            (void)m_impl->textures.DetachToRetired(TextureHandle(handleRaw), backendId);
            break;
        case ResourceKind::Sampler:
            (void)m_impl->samplers.DetachToRetired(SamplerHandle(handleRaw), backendId);
            break;
        case ResourceKind::ShaderModule:
            (void)m_impl->shaders.DetachToRetired(ShaderModuleHandle(handleRaw), backendId);
            break;
        case ResourceKind::RenderPipeline:
            (void)m_impl->pipelines.DetachToRetired(RenderPipelineHandle(handleRaw), backendId);
            break;
        default:
            break;
    }
}

void WebGL2Device::OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept {
    if (m_impl == nullptr || m_impl->contextLost) {
        return;
    }
    if (kind == ResourceKind::Buffer) {
        GlBufferEntry entry{};
        if (m_impl->buffers.Take(BufferHandle(handleRaw), backendId, entry)) {
            InvalidateBufferFromCaches(*m_impl, entry.handleRaw, entry.glBuffer);
            if (entry.glBuffer != 0) {
                GLuint id = entry.glBuffer;
                glDeleteBuffers(1, &id);
            }
        }
    } else if (kind == ResourceKind::Texture) {
        GlTextureEntry entry{};
        if (m_impl->textures.Take(TextureHandle(handleRaw), backendId, entry)) {
            InvalidateTextureFromCaches(*m_impl, entry.handleRaw, entry.glTexture);
            for (size_t i = m_impl->fbos.Size(); i > 0; --i) {
                GlFboEntry* fbo = m_impl->fbos.TryGet(i - 1u);
                if (fbo == nullptr) continue;
                bool refs = fbo->key.depthTexture == handleRaw;
                for (u32 c = 0; c < fbo->key.colorCount; ++c) {
                    if (fbo->key.colorTextures[c] == handleRaw) refs = true;
                }
                if (refs) {
                    if (fbo->glFbo != 0) {
                        if (m_impl->boundFbo == fbo->glFbo) {
                            glBindFramebuffer(GL_FRAMEBUFFER, 0);
                            m_impl->boundFbo = 0;
                        }
                        GLuint id = fbo->glFbo;
                        glDeleteFramebuffers(1, &id);
                    }
                    EraseAt(m_impl->fbos, i - 1u);
                }
            }
            if (!entry.isDefaultFramebuffer && entry.glTexture != 0) {
                GLuint id = entry.glTexture;
                glDeleteTextures(1, &id);
            }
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
        GlSamplerEntry entry{};
        if (m_impl->samplers.Take(SamplerHandle(handleRaw), backendId, entry)) {
            InvalidateSamplerFromCaches(*m_impl, entry.handleRaw, entry.glSampler);
            if (entry.glSampler != 0) {
                GLuint id = entry.glSampler;
                glDeleteSamplers(1, &id);
            }
        }
    } else if (kind == ResourceKind::ShaderModule) {
        GlShaderEntry entry{};
        if (m_impl->shaders.Take(ShaderModuleHandle(handleRaw), backendId, entry)) {
            if (entry.glShader != 0) {
                glDeleteShader(static_cast<GLuint>(entry.glShader));
            }
        }
    } else if (kind == ResourceKind::RenderPipeline) {
        GlPipelineEntry entry{};
        if (m_impl->pipelines.Take(RenderPipelineHandle(handleRaw), backendId, entry)) {
            ReleaseProgramRef(*m_impl, entry.programId);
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
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 runtime is not initialized", 0));
    }
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    GlPipelineEntry* existing = m_impl->pipelines.Find(pipeline);
    if (existing == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidHandle, "pipeline handle is stale or invalid", 0));
    }
    const GlProgramEntry* oldProg = FindProgramById(*m_impl, existing->programId);
    if (oldProg == nullptr) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "pipeline program record missing", 0));
    }
    u32 newVertex = 0;
    if (!CompileGlShader(newVertex, vertexSource, ShaderStage::Vertex, *m_impl)) {
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::CompileFailed, 0));
    }
    u32 newFragment = 0;
    if (!CompileGlShader(newFragment, fragmentSource, ShaderStage::Fragment, *m_impl)) {
        glDeleteShader(static_cast<GLuint>(newVertex));
        (void)DrainGlError();
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::CompileFailed, 0));
    }
    u32 newProgram = 0;
    const bool linked = LinkGlProgram(newProgram, newVertex, newFragment, *m_impl, vertexSource, fragmentSource);
    glDeleteShader(static_cast<GLuint>(newVertex));
    glDeleteShader(static_cast<GLuint>(newFragment));
    (void)DrainGlError();
    if (!linked) {
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::CompileFailed, 0));
    }
    ScopedProgramScratch candScratch(m_allocator);
    if (candScratch.ptr == nullptr) {
        DeleteGlProgramSafe(*m_impl, newProgram);
        (void)DrainGlError();
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "program scratch allocation failed", 0));
    }
    GlProgramEntry& candidate = *candScratch.ptr;
    candidate = *oldProg;
    candidate.programId = ++m_impl->nextProgramId;
    candidate.glProgram = newProgram;
    candidate.refCount = 1u;
    // Recompiled program gets unique identity so it won't falsely share with old shader handles.
    candidate.vsHandleRaw = 0;
    candidate.fsHandleRaw = 0;
    if (!ReflectProgram(*m_impl, candidate, newProgram)) {
        DeleteGlProgramSafe(*m_impl, newProgram);
        (void)DrainGlError();
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::CompileFailed, 0));
    }
    if (existing->hasProgramDesc) {
        ErrorCode pipeCode = ErrorCode::Ok;
        const RenderPipelineRecord* pipelineRecord = m_pipelines.Find(pipeline, pipeCode);
        if (pipelineRecord == nullptr) {
            DeleteGlProgramSafe(*m_impl, newProgram);
            (void)DrainGlError();
            return Result<void>::Failure(
                    NOVA_GL_ERROR(pipeCode, "pipeline record missing during recompile", 0));
        }
        ErrorCode bindErr = ErrorCode::Ok;
        if (!BuildAndBindProgramPlan(*m_impl, m_contextInfo, m_caps.limits, pipelineRecord->info,
                                     pipelineRecord->info.layout, *this, candidate, bindErr)) {
            DeleteGlProgramSafe(*m_impl, newProgram);
            (void)DrainGlError();
            return Result<void>::Failure(
                    NOVA_GL_DIAG_ERROR(*m_impl, bindErr, 0));
        }
    } else {
        if (candidate.blockCount > candidate.bindingPlan.uboCount ||
            (candidate.bindingPlan.uboCount > 1u && candidate.blockCount != candidate.bindingPlan.uboCount)) {
            DeleteGlProgramSafe(*m_impl, newProgram);
            (void)DrainGlError();
            NOVA_GL_SET_DIAG(*m_impl, "recompiled program active uniform blocks mismatch pipeline binding plan");
            return Result<void>::Failure(
                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidState, 0));
        }
        if (candidate.samplerUniformCount > candidate.bindingPlan.samplerCount ||
            (candidate.bindingPlan.samplerCount > 1u &&
             candidate.samplerUniformCount != candidate.bindingPlan.samplerCount)) {
            DeleteGlProgramSafe(*m_impl, newProgram);
            (void)DrainGlError();
            NOVA_GL_SET_DIAG(*m_impl, "recompiled program active samplers mismatch pipeline binding plan");
            return Result<void>::Failure(
                    NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InvalidState, 0));
        }
        for (u32 i = 0; i < candidate.blockCount; ++i) {
            candidate.blocks[i].glBindingPoint = i;
            glUniformBlockBinding(static_cast<GLuint>(newProgram), candidate.blocks[i].index, i);
            ++m_impl->state.stats.linkTimeUniformBindings;
            candidate.bindingPlan.ubos[i].minByteSize = candidate.blocks[i].dataSize;
        }
        if (candidate.samplerUniformCount > 0u) {
            ApplyProgram(*m_impl, newProgram);
            for (u32 i = 0; i < candidate.samplerUniformCount; ++i) {
                const u32 unit = candidate.bindingPlan.samplers[i].unit;
                candidate.samplerUniforms[i].textureUnit = unit;
                glUniform1i(candidate.samplerUniforms[i].location, static_cast<GLint>(unit));
                ++m_impl->state.stats.linkTimeUniformBindings;
            }
        }
    }
    if (!PushBack(m_impl->programs, candidate)) {
        DeleteGlProgramSafe(*m_impl, newProgram);
        (void)DrainGlError();
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "program table allocation failed", 0));
    }
    ++m_impl->programStats.programsLinked;
    const u64 oldProgramId = existing->programId;
    existing->programId = candidate.programId;
    existing->glProgram = newProgram;
    ReleaseProgramRef(*m_impl, oldProgramId);
    m_impl->programStats.livePrograms = m_impl->programs.Size();
    (void)DrainGlError();
    return Result<void>::Success();
}

#if NOVA_RHI_ENABLE_TEST_HOOKS
Result<void> WebGL2Device::TriggerContextLossForTest() noexcept {
    if (m_impl == nullptr || m_impl->contextLost) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "WebGL2 context is already lost or unavailable", 0));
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
        NOVA_GL_SET_DIAG(*m_impl, "WEBGL_lose_context loseContext() did not lose the context");
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InternalError, 0));
    }
    m_impl->contextLost = true;
    m_contextInfo.contextLost = true;
    ClearGlMapsWithoutDelete(*m_impl);

    const u32 newEpoch = AllocateNextDeviceEpoch();
    if (newEpoch == 0u) {
        MarkDeviceLost(ErrorCode::OutOfCapacity);
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfCapacity, "device epoch counter exhausted", 0));
    }
    if (!ResetResourceTablesForNewEpoch(newEpoch)) {
        MarkDeviceLost(ErrorCode::OutOfMemory);
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::OutOfMemory, "failed to reset device tables for new context epoch", 0));
    }
    MarkDeviceLost(ErrorCode::DeviceLost);
    return Result<void>::Success();
}

Result<void> WebGL2Device::FinishContextRestoreForTest() noexcept {
    if (m_impl == nullptr || !m_impl->contextLost) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::InvalidState, "no WebGL2 context loss is pending", 0));
    }
    if (emscripten_is_webgl_context_lost(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_contextHandle))) {
        NOVA_GL_SET_DIAG(*m_impl, "WebGL2 context is still lost; wait for webglcontextrestored");
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::DeviceLost, 0));
    }
    if (emscripten_webgl_make_context_current(static_cast<EMSCRIPTEN_WEBGL_CONTEXT_HANDLE>(m_contextHandle)) !=
        EMSCRIPTEN_RESULT_SUCCESS) {
        return Result<void>::Failure(
                NOVA_GL_ERROR(ErrorCode::DeviceLost, "could not make restored WebGL2 context current", 0));
    }
    if (m_impl->failNextRestore) {
        m_impl->failNextRestore = false;
        NOVA_GL_SET_DIAG(*m_impl, "injected WebGL2 restore failure; device remains lost and retryable");
        return Result<void>::Failure(
                NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InternalError, 0));
    }
    // A draw or upload can observe loss before the explicit loss hook runs.
    // Never reattach the previous context generation's sync slots on restore.
    (void)AccessSync(*m_impl, SyncOp::ForgetContext);
    if (!InitializeGlRuntime(*this, *m_impl)) {
        return Result<void>::Failure(NOVA_GL_DIAG_ERROR(*m_impl, ErrorCode::InternalError, 0));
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
#endif

#else

// ---------------------------------------------------------------------------
// Native host: clean unavailable stubs (header compiles and links natively).
// ---------------------------------------------------------------------------

WebGL2Device::WebGL2Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                           const WebGL2ContextInfo& contextInfo, int contextHandle, bool, bool) noexcept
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
WebGL2ProgramStats WebGL2Device::GetProgramStats() const noexcept { return WebGL2ProgramStats{}; }
WebGL2SyncStats WebGL2Device::GetSyncStats() const noexcept { return WebGL2SyncStats{}; }
void WebGL2Device::InvalidateStateCache() noexcept {}
void WebGL2Device::SetForceRebind(bool) noexcept {}
bool WebGL2Device::ForceRebindEnabled() const noexcept { return false; }
#if NOVA_RHI_ENABLE_TEST_HOOKS
void WebGL2Device::SimulateExternalGlStateMutationForTest() noexcept {}
void WebGL2Device::SimulateNextFenceTimeoutsForTest(u32) noexcept {}
void WebGL2Device::SimulateNextFenceWaitFailureForTest() noexcept {}
void WebGL2Device::SimulateNextFenceCreateFailureForTest() noexcept {}
void WebGL2Device::SimulateNextRestoreFailureForTest() noexcept {}
Result<void> WebGL2Device::TriggerContextLossForTest() noexcept { return NativeUnavailable(); }
Result<void> WebGL2Device::FinishContextRestoreForTest() noexcept { return NativeUnavailable(); }
#endif
Result<WebGL2DefaultFramebuffer> WebGL2Device::AcquireDefaultFramebuffer() noexcept {
    return NativeUnavailableResult<WebGL2DefaultFramebuffer>();
}
Result<void> WebGL2Device::ReleaseDefaultFramebuffer() noexcept { return NativeUnavailable(); }
bool WebGL2Device::IsDefaultFramebufferView(TextureViewHandle) const noexcept { return false; }
Result<void> WebGL2Device::GenerateMipmaps(TextureHandle) noexcept { return NativeUnavailable(); }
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
Result<void> WebGL2Device::RecompilePipeline(RenderPipelineHandle, StringView, StringView) noexcept {
    return NativeUnavailable();
}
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
void WebGL2Device::OnBackendRetire(ResourceKind, u64, u64, SubmissionToken) noexcept {}
void WebGL2Device::OnBackendDestroy(ResourceKind, u64, u64) noexcept {}
Result<void> WebGL2Device::OnBackendPreflightFrame(const FramePreflightRequest&) const noexcept {
    return Result<void>::Failure(NOVA_GL_ERROR(ErrorCode::UnsupportedPlatform, "WebGL2Device requires Emscripten/WebGL2", 0));
}

#endif

} // namespace nova::rhi::webgl2
