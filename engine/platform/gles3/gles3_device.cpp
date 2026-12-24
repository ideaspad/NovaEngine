#include "gles3_device.hpp"

#include <new>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "binding/binding.hpp"
#include "binding/pipeline.hpp"
#include "commands/command_encoder.hpp"
#include "commands/command_stream.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"

#if defined(__ANDROID__)
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/native_window.h>
#endif

namespace nova::rhi::gles3 {

namespace {

using rhi::i32;
using rhi::u8;
using rhi::u32;
using rhi::u64;

[[nodiscard]] Error MakeGles3Error(ErrorCode code, const char* msg, u32 pos = 0) noexcept {
    return Error{code, StringView("RHI.GLES3"), StringView(msg), pos};
}

template <typename T>
[[nodiscard]] bool AppendTo(Array<T>& arr, T&& val) noexcept {
    if (arr.Size() >= arr.Capacity()) {
        const size_t nextCap = arr.Capacity() == 0 ? 8u : arr.Capacity() * 2u;
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    return arr.TryPushBack(std::move(val));
}

template <typename T>
[[nodiscard]] bool AppendCopyTo(Array<T>& arr, const T& val) noexcept {
    if (arr.Size() >= arr.Capacity()) {
        const size_t nextCap = arr.Capacity() == 0 ? 8u : arr.Capacity() * 2u;
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    return arr.TryPushBack(val);
}

[[nodiscard]] bool ResizeZeroBytes(Array<u8>& arr, size_t count) noexcept {
    arr.Clear();
    if (count == 0) {
        return true;
    }
    if (!arr.Reserve(count)) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!arr.TryPushBack(static_cast<u8>(0))) {
            return false;
        }
    }
    return true;
}

void CopyCString(char* dst, size_t dstSize, const char* src) noexcept {
    if (dst == nullptr || dstSize == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dstSize) {
        n = dstSize - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

[[nodiscard]] u32 ComputeUnpackAlignment(u64 bytesPerRow) noexcept {
    if ((bytesPerRow % 8u) == 0u) {
        return 8u;
    }
    if ((bytesPerRow % 4u) == 0u) {
        return 4u;
    }
    if ((bytesPerRow % 2u) == 0u) {
        return 2u;
    }
    return 1u;
}

[[nodiscard]] bool BlendComponentEqual(const BlendComponent& a, const BlendComponent& b) noexcept {
    return a.srcFactor == b.srcFactor && a.dstFactor == b.dstFactor && a.operation == b.operation;
}

[[nodiscard]] bool BlendStateEqual(const BlendState& a, const BlendState& b) noexcept {
    if (a.enabled != b.enabled) {
        return false;
    }
    if (!a.enabled) {
        return true;
    }
    return BlendComponentEqual(a.color, b.color) && BlendComponentEqual(a.alpha, b.alpha);
}

[[nodiscard]] bool DepthStateEqual(const DepthStencilState& a, const DepthStencilState& b) noexcept {
    return a.format == b.format && a.depthWriteEnabled == b.depthWriteEnabled &&
           a.depthCompare == b.depthCompare && a.stencilEnabled == b.stencilEnabled;
}

[[nodiscard]] bool PrimitiveStateEqual(const PrimitiveState& a, const PrimitiveState& b) noexcept {
    return a.topology == b.topology && a.cullMode == b.cullMode && a.frontFace == b.frontFace;
}

#if defined(__ANDROID__)

struct GlFormatSpec {
    GLenum internalFormat = 0;
    GLenum format = 0;
    GLenum type = 0;
    bool depth = false;
    bool stencil = false;
    bool valid = false;
};

[[nodiscard]] GlFormatSpec TranslateFormat(Format f) noexcept {
    switch (f) {
        case Format::R8Unorm:
            return {GL_R8, GL_RED, GL_UNSIGNED_BYTE, false, false, true};
        case Format::RG8Unorm:
            return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, false, false, true};
        case Format::RGBA8Unorm:
            return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false, true};
        case Format::RGBA8Srgb:
            return {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false, true};
        case Format::R16Float:
            return {GL_R16F, GL_RED, GL_HALF_FLOAT, false, false, true};
        case Format::RG16Float:
            return {GL_RG16F, GL_RG, GL_HALF_FLOAT, false, false, true};
        case Format::RGBA16Float:
            return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false, false, true};
        case Format::R32Float:
            return {GL_R32F, GL_RED, GL_FLOAT, false, false, true};
        case Format::R32Uint:
            return {GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, false, false, true};
        case Format::RGB10A2Unorm:
            return {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, false, false, true};
        case Format::RG11B10Float:
            return {GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV, false, false, true};
        case Format::D16Unorm:
            return {GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, true, false, true};
        case Format::D24UnormS8Uint:
            return {GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, true, true, true};
        case Format::D32Float:
            return {GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, true, false, true};
        default:
            return {};
    }
}

[[nodiscard]] GLenum TranslateAddressMode(AddressMode mode) noexcept {
    switch (mode) {
        case AddressMode::ClampToEdge: return GL_CLAMP_TO_EDGE;
        case AddressMode::Repeat: return GL_REPEAT;
        case AddressMode::MirrorRepeat: return GL_MIRRORED_REPEAT;
    }
    return GL_CLAMP_TO_EDGE;
}

[[nodiscard]] GLenum TranslateMinFilter(FilterMode minF, FilterMode mipF) noexcept {
    if (minF == FilterMode::Linear) {
        return mipF == FilterMode::Linear ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST;
    }
    return mipF == FilterMode::Linear ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST;
}

[[nodiscard]] GLenum TranslateCompareOp(CompareOp op) noexcept {
    switch (op) {
        case CompareOp::Never: return GL_NEVER;
        case CompareOp::Less: return GL_LESS;
        case CompareOp::Equal: return GL_EQUAL;
        case CompareOp::LessEqual: return GL_LEQUAL;
        case CompareOp::Greater: return GL_GREATER;
        case CompareOp::NotEqual: return GL_NOTEQUAL;
        case CompareOp::GreaterEqual: return GL_GEQUAL;
        case CompareOp::Always: return GL_ALWAYS;
    }
    return GL_ALWAYS;
}

[[nodiscard]] GLenum TranslateBlendFactor(BlendFactor f) noexcept {
    switch (f) {
        case BlendFactor::Zero: return GL_ZERO;
        case BlendFactor::One: return GL_ONE;
        case BlendFactor::SrcColor: return GL_SRC_COLOR;
        case BlendFactor::OneMinusSrcColor: return GL_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha: return GL_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DstColor: return GL_DST_COLOR;
        case BlendFactor::OneMinusDstColor: return GL_ONE_MINUS_DST_COLOR;
        case BlendFactor::DstAlpha: return GL_DST_ALPHA;
        case BlendFactor::OneMinusDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
    }
    return GL_ONE;
}

[[nodiscard]] GLenum TranslateBlendOp(BlendOp op) noexcept {
    switch (op) {
        case BlendOp::Add: return GL_FUNC_ADD;
        case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
        case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
        case BlendOp::Min: return GL_MIN;
        case BlendOp::Max: return GL_MAX;
    }
    return GL_FUNC_ADD;
}

[[nodiscard]] GLenum TranslateTopology(PrimitiveTopology topo) noexcept {
    switch (topo) {
        case PrimitiveTopology::TriangleList: return GL_TRIANGLES;
        case PrimitiveTopology::TriangleStrip: return GL_TRIANGLE_STRIP;
        case PrimitiveTopology::LineList: return GL_LINES;
        case PrimitiveTopology::PointList: return GL_POINTS;
    }
    return GL_TRIANGLES;
}

[[nodiscard]] GLenum BufferTargetForUsage(BufferUsage usage) noexcept {
    if (HasUsage(usage, BufferUsage::Index)) {
        return GL_ELEMENT_ARRAY_BUFFER;
    }
    if (HasUsage(usage, BufferUsage::Uniform)) {
        return GL_UNIFORM_BUFFER;
    }
    if (HasUsage(usage, BufferUsage::Vertex)) {
        return GL_ARRAY_BUFFER;
    }
    return GL_COPY_WRITE_BUFFER;
}

struct GlVertexFormatSpec {
    GLenum type = GL_FLOAT;
    bool integer = false;
    GLboolean normalized = GL_FALSE;
    bool valid = false;
};

// Validate the linked ES interface while the copied stage aliases still have
// their exact names. Names and binding points come exclusively from the package.
[[nodiscard]] bool BindProgramInterface(GLuint program, const OwnedPipelineProgramDesc& desc,
                                        const Gles3ContextInfo& caps) noexcept {
    for (size_t i = 0; i < desc.uniformBlocks.Size(); ++i) {
        const auto& block = desc.uniformBlocks.Data()[i];
        if (block.bindingPoint >= static_cast<u32>(caps.maxUniformBufferBindings)) {
            return false;
        }
        for (u32 a = 0; a < block.aliasCount; ++a) {
            const auto& alias = block.aliases[a];
            const char* name = alias.name.TryCStr();
            if (name == nullptr) {
                return false;
            }
            const GLuint index = glGetUniformBlockIndex(program, name);
            if (index == GL_INVALID_INDEX && alias.mayOptimize) {
                continue;
            }
            if (index == GL_INVALID_INDEX) {
                return false;
            }
            GLint bytes = 0;
            glGetActiveUniformBlockiv(program, index, GL_UNIFORM_BLOCK_DATA_SIZE, &bytes);
            if (bytes <= 0 || static_cast<u32>(bytes) != block.byteSize) {
                return false;
            }
            glUniformBlockBinding(program, index, block.bindingPoint);
        }
    }
    GLint blockCount = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &blockCount);
    for (GLint index = 0; index < blockCount; ++index) {
        bool found = false;
        for (size_t i = 0; i < desc.uniformBlocks.Size(); ++i) {
            const auto& block = desc.uniformBlocks.Data()[i];
            for (u32 a = 0; a < block.aliasCount; ++a) {
                if (glGetUniformBlockIndex(program, block.aliases[a].name.Data()) == static_cast<GLuint>(index)) {
                    found = true;
                }
            }
        }
        if (!found) {
            return false;
        }
    }
    u32 vertexUnits = 0u;
    u32 fragmentUnits = 0u;
    for (size_t i = 0; i < desc.combinedSamplers.Size(); ++i) {
        const auto& pair = desc.combinedSamplers.Data()[i];
        if (pair.textureUnit >= static_cast<u32>(caps.maxCombinedTextureImageUnits)) {
            return false;
        }
        if (HasStage(pair.visibility, ShaderStage::Vertex)) {
            ++vertexUnits;
        }
        if (HasStage(pair.visibility, ShaderStage::Fragment)) {
            ++fragmentUnits;
        }
        for (u32 a = 0; a < pair.aliasCount; ++a) {
            const auto& alias = pair.aliases[a];
            const char* name = alias.name.TryCStr();
            if (name == nullptr) {
                return false;
            }
            const GLint location = glGetUniformLocation(program, name);
            if (location == -1 && alias.mayOptimize) {
                continue;
            }
            if (location == -1) {
                return false;
            }
            glUniform1i(location, static_cast<GLint>(pair.textureUnit));
        }
    }
    GLint maxVsUnits = 0;
    glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &maxVsUnits);
    if (maxVsUnits < 0) {
        maxVsUnits = 0;
    }
    if (vertexUnits > static_cast<u32>(maxVsUnits) ||
        fragmentUnits > static_cast<u32>(caps.maxTextureImageUnits > 0 ? caps.maxTextureImageUnits : 0)) {
        return false;
    }
    GLint count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    for (GLint i = 0; i < count; ++i) {
        const GLuint index = static_cast<GLuint>(i);
        GLint block = -1;
        glGetActiveUniformsiv(program, 1, &index, GL_UNIFORM_BLOCK_INDEX, &block);
        if (block >= 0) {
            continue;
        }
        char name[512]{};
        GLint size = 0;
        GLenum type = 0;
        GLsizei n = 0;
        glGetActiveUniform(program, index, sizeof(name), &n, &size, &type, name);
        if (type != GL_SAMPLER_2D || size != 1 || n <= 0 || n >= static_cast<GLsizei>(sizeof(name) - 1u)) {
            return false;
        }
        bool found = false;
        for (size_t j = 0; j < desc.combinedSamplers.Size(); ++j) {
            const auto& pair = desc.combinedSamplers.Data()[j];
            for (u32 a = 0; a < pair.aliasCount; ++a) {
                if (pair.aliases[a].name.View() == StringView(name)) {
                    found = true;
                }
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] GlVertexFormatSpec TranslateVertexFormat(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float32:
        case VertexFormat::Float32x2:
        case VertexFormat::Float32x3:
        case VertexFormat::Float32x4:
            return {GL_FLOAT, false, GL_FALSE, true};
        case VertexFormat::Uint8x4:
            return {GL_UNSIGNED_BYTE, true, GL_FALSE, true};
        case VertexFormat::Uint16x2:
        case VertexFormat::Uint16x4:
            return {GL_UNSIGNED_SHORT, true, GL_FALSE, true};
        case VertexFormat::Uint32:
            return {GL_UNSIGNED_INT, true, GL_FALSE, true};
        case VertexFormat::Unorm8x4:
            return {GL_UNSIGNED_BYTE, false, GL_TRUE, true};
    }
    return {};
}

#endif

} // namespace

namespace detail {

struct BufferEntry {
    u64 handleRaw = 0;
    u32 glId = 0;
    u64 size = 0;
    BufferUsage usage = BufferUsage::None;
    Array<u8> mockBytes;
};

struct TextureEntry {
    u64 handleRaw = 0;
    u32 glId = 0;
    NormalizedTextureDesc desc{};
    Array<u8> mockPixels;
    // Direct draws store the logical top in the last GL row. Uploads and
    // OffscreenFbo draws store it in row zero.
    bool directRows = false;
    u64 presentWrite = 0;
    u64 acquiredAfter = 0;
};

struct SamplerEntry {
    u64 handleRaw = 0;
    u32 glId = 0;
    NormalizedSamplerDesc desc{};
};

struct ShaderEntry {
    u64 handleRaw = 0;
    u32 glId = 0;
    ShaderStage stage = ShaderStage::None;
    String source;
};

struct PipelineEntry {
    u64 handleRaw = 0;
    u32 glProgram = 0;
    PrimitiveState primitive{};
    DepthStencilState depthStencil{};
    BlendState blend{};
    u8 colorWriteMask = 0x0F;
    Array<NormalizedVertexBuffer> vertexBuffers;
    Array<NormalizedVertexAttribute> vertexAttributes;
    bool offscreen = false;
    bool hasPerInstanceSlot = false;
};

struct FboCacheEntry {
    u64 colorViewHandles[kMaxRenderPassColorAttachments] = {};
    u32 colorCount = 0;
    u64 depthViewHandle = 0;
    u32 glFbo = 0;
    u32 width = 0;
    u32 height = 0;
};

struct StateCache {
    bool valid = false;
    u32 activeProgram = 0;
    BlendState blend{};
    u8 colorWriteMask = 0x0F;
    DepthStencilState depth{};
    PrimitiveState primitive{};
    bool viewportSet = false;
    i32 vpX = 0;
    i32 vpY = 0;
    i32 vpW = 0;
    i32 vpH = 0;
    float vpMinD = 0.0f;
    float vpMaxD = 1.0f;
    bool scissorEnabled = false;
    i32 scX = 0;
    i32 scY = 0;
    i32 scW = 0;
    i32 scH = 0;
};

struct Impl {
    AllocatorContext allocator{};
    bool mockMode = false;
    bool depthEnabled = true;
    bool stencilEnabled = false;
    u32 swapInterval = 1;
    u32 nextMockId = 100;
    u32 sharedVao = 0;
    u32 enabledAttribMask = 0;
    u32 instancedDivisorMask = 0;
    i32 maxVertexTextureImageUnits = 0;
#if defined(__ANDROID__)
    static constexpr u32 kFenceCount = 64;
    struct Pending {
        GLsync fence = nullptr;
        u64 value = 0;
    };
    Pending pending[kFenceCount]{};
    u32 head = 0;
    u32 count = 0;
    GLuint presentFbo = 0;
    void DropHead() noexcept {
        glDeleteSync(pending[head].fence);
        head = (head + 1u) % kFenceCount;
        --count;
    }
#endif
    u32 lastUnpackAlignment = 4;
    i32 lastViewportGlY = 0;
    i32 lastScissorGlY = 0;
    String lastDiagnostic;
    Gles3StateCacheStats stats{};
    StateCache cache{};

#if defined(__ANDROID__)
    EGLDisplay eglDisplay = EGL_NO_DISPLAY;
    EGLConfig eglConfig = nullptr;
    EGLContext eglContext = EGL_NO_CONTEXT;
    EGLSurface eglSurface = EGL_NO_SURFACE;
#endif

    Array<BufferEntry> buffers;
    Array<TextureEntry> textures;
    Array<SamplerEntry> samplers;
    Array<ShaderEntry> shaders;
    Array<PipelineEntry> pipelines;
    Array<FboCacheEntry> fbos;

    explicit Impl(AllocatorContext alloc) noexcept
        : allocator(alloc),
          lastDiagnostic(alloc),
          buffers(alloc),
          textures(alloc),
          samplers(alloc),
          shaders(alloc),
          pipelines(alloc),
          fbos(alloc) {}

    [[nodiscard]] BufferEntry* FindBuffer(u64 raw) noexcept {
        for (size_t i = 0; i < buffers.Size(); ++i) {
            if (buffers.Data()[i].handleRaw == raw) {
                return &buffers.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] TextureEntry* FindTexture(u64 raw) noexcept {
        for (size_t i = 0; i < textures.Size(); ++i) {
            if (textures.Data()[i].handleRaw == raw) {
                return &textures.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] SamplerEntry* FindSampler(u64 raw) noexcept {
        for (size_t i = 0; i < samplers.Size(); ++i) {
            if (samplers.Data()[i].handleRaw == raw) {
                return &samplers.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] ShaderEntry* FindShader(u64 raw) noexcept {
        for (size_t i = 0; i < shaders.Size(); ++i) {
            if (shaders.Data()[i].handleRaw == raw) {
                return &shaders.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] PipelineEntry* FindPipeline(u64 raw) noexcept {
        for (size_t i = 0; i < pipelines.Size(); ++i) {
            if (pipelines.Data()[i].handleRaw == raw) {
                return &pipelines.Data()[i];
            }
        }
        return nullptr;
    }

    void SetDiagnostic(const char* text) noexcept {
        (void)lastDiagnostic.TryAssign(StringView(text != nullptr ? text : ""));
    }

    void ClearFboCache() noexcept {
#if defined(__ANDROID__)
        if (!mockMode && eglDisplay != EGL_NO_DISPLAY && eglContext != EGL_NO_CONTEXT) {
            for (size_t i = 0; i < fbos.Size(); ++i) {
                if (fbos.Data()[i].glFbo != 0) {
                    GLuint id = fbos.Data()[i].glFbo;
                    glDeleteFramebuffers(1, &id);
                }
            }
        }
#endif
        fbos.Clear();
    }

    void DestroyAllGlAndEgl() noexcept {
        ClearFboCache();
#if defined(__ANDROID__)
        if (!mockMode && eglDisplay != EGL_NO_DISPLAY && eglContext != EGL_NO_CONTEXT) {
            while (count != 0u) {
                DropHead();
            }
            if (presentFbo != 0u) {
                glDeleteFramebuffers(1, &presentFbo);
            }
            for (size_t i = 0; i < pipelines.Size(); ++i) {
                if (pipelines.Data()[i].glProgram != 0) {
                    glDeleteProgram(pipelines.Data()[i].glProgram);
                }
            }
            for (size_t i = 0; i < shaders.Size(); ++i) {
                if (shaders.Data()[i].glId != 0) {
                    glDeleteShader(shaders.Data()[i].glId);
                }
            }
            for (size_t i = 0; i < samplers.Size(); ++i) {
                if (samplers.Data()[i].glId != 0) {
                    GLuint id = samplers.Data()[i].glId;
                    glDeleteSamplers(1, &id);
                }
            }
            for (size_t i = 0; i < textures.Size(); ++i) {
                if (textures.Data()[i].glId != 0) {
                    GLuint id = textures.Data()[i].glId;
                    glDeleteTextures(1, &id);
                }
            }
            for (size_t i = 0; i < buffers.Size(); ++i) {
                if (buffers.Data()[i].glId != 0) {
                    GLuint id = buffers.Data()[i].glId;
                    glDeleteBuffers(1, &id);
                }
            }
            if (sharedVao != 0) {
                GLuint vao = sharedVao;
                glDeleteVertexArrays(1, &vao);
                sharedVao = 0;
            }
            eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (eglSurface != EGL_NO_SURFACE && eglDisplay != EGL_NO_DISPLAY) {
            eglDestroySurface(eglDisplay, eglSurface);
            eglSurface = EGL_NO_SURFACE;
        }
        if (eglContext != EGL_NO_CONTEXT && eglDisplay != EGL_NO_DISPLAY) {
            eglDestroyContext(eglDisplay, eglContext);
            eglContext = EGL_NO_CONTEXT;
        }
        if (eglDisplay != EGL_NO_DISPLAY) {
            eglTerminate(eglDisplay);
            eglDisplay = EGL_NO_DISPLAY;
        }
#endif
        pipelines.Clear();
        shaders.Clear();
        samplers.Clear();
        textures.Clear();
        buffers.Clear();
    }
};

} // namespace detail

bool Gles3Device::IsAndroidEglAvailable() noexcept {
#if defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

Gles3Device::Gles3Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                         detail::Impl* impl, const Gles3ContextInfo& info) noexcept
    : DeviceBase(allocator, caps, desc), m_impl(impl), m_contextInfo(info) {}

Gles3Device::~Gles3Device() {
    EnqueueAllDeferredForTeardown();
    CollectGarbage();
    if (m_impl != nullptr) {
        AllocatorContext alloc = m_impl->allocator;
        m_impl->DestroyAllGlAndEgl();
        m_impl->~Impl();
        (void)alloc.DeallocateRaw(m_impl, sizeof(detail::Impl), alignof(detail::Impl));
        m_impl = nullptr;
    }
}

Result<Unique<Gles3Device>> Gles3Device::Create(AllocatorContext allocator, const Gles3DeviceDesc& desc,
                                                String* outDiagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<Unique<Gles3Device>>::Failure(
                MakeGles3Error(ErrorCode::InvalidArgument, "allocator context is invalid"));
    }
    constexpr u32 kMaxEglInt = static_cast<u32>(INT32_MAX);
    if (desc.width > kMaxEglInt || desc.height > kMaxEglInt || desc.swapInterval > kMaxEglInt) {
        return Result<Unique<Gles3Device>>::Failure(
                MakeGles3Error(ErrorCode::InvalidArgument, "GLES3 surface extent or swapInterval exceeds EGLint bounds"));
    }

#if !defined(__ANDROID__)
    if (!desc.enableMockDriverForTests) {
        if (outDiagnostic != nullptr) {
            (void)outDiagnostic->TryAssign(StringView("Android EGL/GLES3 backend requires __ANDROID__ runtime"));
        }
        return Result<Unique<Gles3Device>>::Failure(
                MakeGles3Error(ErrorCode::UnsupportedPlatform, "Android EGL/GLES3 requires Android platform"));
    }
#endif

    void* rawImpl = allocator.AllocateRaw(sizeof(detail::Impl), alignof(detail::Impl));
    if (rawImpl == nullptr) {
        return Result<Unique<Gles3Device>>::Failure(
                MakeGles3Error(ErrorCode::OutOfMemory, "failed to allocate Gles3Device impl"));
    }
    detail::Impl* impl = new (rawImpl) detail::Impl(allocator);
    impl->depthEnabled = desc.depth;
    impl->stencilEnabled = desc.stencil;
    impl->swapInterval = desc.swapInterval;

    auto destroyImpl = [&]() {
        impl->DestroyAllGlAndEgl();
        impl->~Impl();
        (void)allocator.DeallocateRaw(impl, sizeof(detail::Impl), alignof(detail::Impl));
    };

    Gles3ContextInfo info{};
    info.contextGeneration = 1;
    DeviceCaps caps{};
    caps.backend = BackendType::WebGL2; // Tier0 GLES3/WebGL2 backend family
    caps.tier = DeviceTier::Tier0;
    caps.features = Feature::None;

#if defined(__ANDROID__)
    if (!desc.enableMockDriverForTests) {
        impl->mockMode = false;
        info.isRealAndroidEgl = true;

        impl->eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (impl->eglDisplay == EGL_NO_DISPLAY) {
            destroyImpl();
            return Result<Unique<Gles3Device>>::Failure(
                    MakeGles3Error(ErrorCode::InternalError, "eglGetDisplay failed"));
        }
        EGLint major = 0;
        EGLint minor = 0;
        if (eglInitialize(impl->eglDisplay, &major, &minor) != EGL_TRUE) {
            destroyImpl();
            return Result<Unique<Gles3Device>>::Failure(
                    MakeGles3Error(ErrorCode::InternalError, "eglInitialize failed"));
        }

        const EGLint surfaceType = (desc.nativeWindow != nullptr) ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT;
        const EGLint configAttribs[] = {
            EGL_SURFACE_TYPE, surfaceType,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, desc.depth ? 24 : 0,
            EGL_STENCIL_SIZE, desc.stencil ? 8 : 0,
            EGL_NONE,
        };
        EGLint numConfigs = 0;
        if (eglChooseConfig(impl->eglDisplay, configAttribs, &impl->eglConfig, 1, &numConfigs) != EGL_TRUE ||
            numConfigs < 1) {
            destroyImpl();
            return Result<Unique<Gles3Device>>::Failure(
                    MakeGles3Error(ErrorCode::UnsupportedPlatform, "eglChooseConfig GLES3 failed"));
        }

        if (desc.nativeWindow != nullptr) {
            info.isPbuffer = false;
            impl->eglSurface = eglCreateWindowSurface(
                    impl->eglDisplay, impl->eglConfig,
                    static_cast<EGLNativeWindowType>(desc.nativeWindow), nullptr);
        } else {
            info.isPbuffer = true;
            const EGLint pbAttribs[] = {
                EGL_WIDTH, static_cast<EGLint>(desc.width > 0 ? desc.width : 1u),
                EGL_HEIGHT, static_cast<EGLint>(desc.height > 0 ? desc.height : 1u),
                EGL_NONE,
            };
            impl->eglSurface = eglCreatePbufferSurface(impl->eglDisplay, impl->eglConfig, pbAttribs);
        }
        // Read the thread's EGL error before teardown can replace it.
        auto surfaceError = [&info](const char* message) noexcept {
            const EGLint status = eglGetError();
            const bool lost = !info.isPbuffer && (status == EGL_BAD_NATIVE_WINDOW || status == EGL_BAD_SURFACE);
            return MakeGles3Error(lost ? ErrorCode::SurfaceLost : ErrorCode::InternalError, message,
                                  static_cast<u32>(status));
        };
        if (impl->eglSurface == EGL_NO_SURFACE) {
            const Error error = surfaceError("eglCreateSurface failed");
            destroyImpl();
            return Result<Unique<Gles3Device>>::Failure(error);
        }

        const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        impl->eglContext = eglCreateContext(impl->eglDisplay, impl->eglConfig, EGL_NO_CONTEXT, ctxAttribs);
        if (impl->eglContext == EGL_NO_CONTEXT) {
            destroyImpl();
            return Result<Unique<Gles3Device>>::Failure(
                    MakeGles3Error(ErrorCode::UnsupportedPlatform, "eglCreateContext GLES3 failed"));
        }

        if (eglMakeCurrent(impl->eglDisplay, impl->eglSurface, impl->eglSurface, impl->eglContext) != EGL_TRUE) {
            const Error error = surfaceError("eglMakeCurrent failed");
            destroyImpl();
            return Result<Unique<Gles3Device>>::Failure(error);
        }

        if (!info.isPbuffer) {
            eglSwapInterval(impl->eglDisplay, static_cast<EGLint>(desc.swapInterval));
        }

        EGLint surfW = 0;
        EGLint surfH = 0;
        eglQuerySurface(impl->eglDisplay, impl->eglSurface, EGL_WIDTH, &surfW);
        eglQuerySurface(impl->eglDisplay, impl->eglSurface, EGL_HEIGHT, &surfH);
        info.surfaceWidth = surfW > 0 ? static_cast<u32>(surfW) : desc.width;
        info.surfaceHeight = surfH > 0 ? static_cast<u32>(surfH) : desc.height;

        CopyCString(info.eglVendor, sizeof(info.eglVendor), eglQueryString(impl->eglDisplay, EGL_VENDOR));
        CopyCString(info.eglVersion, sizeof(info.eglVersion), eglQueryString(impl->eglDisplay, EGL_VERSION));
        CopyCString(info.vendor, sizeof(info.vendor), reinterpret_cast<const char*>(glGetString(GL_VENDOR)));
        CopyCString(info.renderer, sizeof(info.renderer), reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
        CopyCString(info.version, sizeof(info.version), reinterpret_cast<const char*>(glGetString(GL_VERSION)));
        CopyCString(info.shadingLanguageVersion, sizeof(info.shadingLanguageVersion),
                    reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)));

        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &info.maxTextureSize);
        glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &info.max3DTextureSize);
        glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &info.maxArrayTextureLayers);
        glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &info.maxTextureImageUnits);
        glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &impl->maxVertexTextureImageUnits);
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &info.maxCombinedTextureImageUnits);
        glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &info.maxColorAttachments);
        glGetIntegerv(GL_MAX_DRAW_BUFFERS, &info.maxDrawBuffers);
        glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &info.maxVertexAttribs);
        glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &info.maxUniformBlockSize);
        glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &info.maxUniformBufferBindings);
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &info.uniformBufferOffsetAlignment);
        glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &info.maxRenderbufferSize);
        glGetIntegerv(GL_MAX_SAMPLES, &info.maxSamples);

        info.supportsEtc2 = true;
        caps.features = caps.features | Feature::TextureCompressionETC2;

        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        impl->sharedVao = vao;
        glBindVertexArray(vao);
    } else
#endif
    {
        impl->mockMode = true;
        info.isRealAndroidEgl = false;
        info.isPbuffer = (desc.nativeWindow == nullptr);
        info.surfaceWidth = desc.width > 0 ? desc.width : 128u;
        info.surfaceHeight = desc.height > 0 ? desc.height : 128u;
        info.supportsEtc2 = true;
        info.maxTextureSize = 4096;
        info.max3DTextureSize = 256;
        info.maxArrayTextureLayers = 256;
        info.maxTextureImageUnits = 16;
        impl->maxVertexTextureImageUnits = 16;
        info.maxCombinedTextureImageUnits = 32;
        info.maxColorAttachments = 4;
        info.maxDrawBuffers = 4;
        info.maxVertexAttribs = 16;
        info.maxUniformBlockSize = 16384;
        info.maxUniformBufferBindings = 24;
        info.uniformBufferOffsetAlignment = 256;
        info.maxRenderbufferSize = 4096;
        info.maxSamples = 4;
        CopyCString(info.eglVendor, sizeof(info.eglVendor), "NovaMockEGL");
        CopyCString(info.eglVersion, sizeof(info.eglVersion), "1.5 Mock");
        CopyCString(info.vendor, sizeof(info.vendor), "NovaMockGLES3");
        CopyCString(info.renderer, sizeof(info.renderer), "Android GLES 3.0 Contract Driver");
        CopyCString(info.version, sizeof(info.version), "OpenGL ES 3.0 NovaMock");
        CopyCString(info.shadingLanguageVersion, sizeof(info.shadingLanguageVersion), "OpenGL ES GLSL ES 3.00");
        caps.features = caps.features | Feature::TextureCompressionETC2;
        impl->sharedVao = impl->nextMockId++;
    }

    caps.limits.maxTextureDimension2D = info.maxTextureSize > 0 ? static_cast<u32>(info.maxTextureSize) : 2048u;
    caps.limits.maxTextureDimension3D = info.max3DTextureSize > 0 ? static_cast<u32>(info.max3DTextureSize) : 256u;
    caps.limits.maxTextureArrayLayers =
            info.maxArrayTextureLayers > 0 ? static_cast<u32>(info.maxArrayTextureLayers) : 256u;
    caps.limits.maxColorAttachments =
            info.maxColorAttachments > 0 ? static_cast<u32>(info.maxColorAttachments) : 4u;
    if (caps.limits.maxColorAttachments > kDefaultMaxColorAttachments) {
        caps.limits.maxColorAttachments = kDefaultMaxColorAttachments;
    }
    caps.limits.maxVertexAttributes =
            info.maxVertexAttribs > 0 ? static_cast<u32>(info.maxVertexAttribs) : 16u;
    const u32 vsUnits = impl->maxVertexTextureImageUnits > 0 ? static_cast<u32>(impl->maxVertexTextureImageUnits) : 0u;
    const u32 fsUnits = info.maxTextureImageUnits > 0 ? static_cast<u32>(info.maxTextureImageUnits) : 0u;
    const u32 combinedUnits =
            info.maxCombinedTextureImageUnits > 0 ? static_cast<u32>(info.maxCombinedTextureImageUnits) : 0u;
    caps.limits.maxVertexTextureImageUnits = vsUnits;
    caps.limits.maxFragmentTextureImageUnits = fsUnits;
    caps.limits.maxCombinedTextureImageUnits = combinedUnits;
    caps.limits.hasPerStageTextureUnitLimits = true;
    caps.limits.maxSampledTexturesPerShaderStage = vsUnits < fsUnits ? vsUnits : fsUnits;
    caps.limits.maxVertexBufferStride = 4096u;
    caps.limits.maxVertexBufferOffset = 0x7FFFFFFFull;
    caps.limits.readbackRowAlignment = 1u;
    caps.limits.readbackOffsetAlignment = 4u;
    caps.limits.supportsIntegerVertexAttributes = true;
    caps.limits.supportsInstancedStepRate = true;
    caps.limits.supportsVertexBufferOffset = true;
    caps.limits.supportsAsyncReadback = false;
    caps.limits.supportsDrawIndexedIndirect = false;
    caps.limits.isLiveHardwareReport = !impl->mockMode;
    caps.limits.maxUniformBufferBindingSize =
            info.maxUniformBlockSize > 0 ? static_cast<u64>(info.maxUniformBlockSize) : 16384u;
    caps.limits.minUniformBufferOffsetAlignment =
            info.uniformBufferOffsetAlignment > 0 ? static_cast<u32>(info.uniformBufferOffsetAlignment) : 256u;

    DeviceDesc baseDesc{};
    baseDesc.backend = BackendType::WebGL2;
    baseDesc.uploadRingBytes = desc.uploadRingBytes;

    Unique<Gles3Device> device = MakeUnique<Gles3Device>(allocator, allocator, caps, baseDesc, impl, info);
    if (!device) {
        destroyImpl();
        return Result<Unique<Gles3Device>>::Failure(
                MakeGles3Error(ErrorCode::OutOfMemory, "failed to allocate Gles3Device"));
    }
    if (!device->IsInitialized()) {
        return Result<Unique<Gles3Device>>::Failure(
                MakeGles3Error(ErrorCode::InternalError, "DeviceBase initialization failed"));
    }
    if (outDiagnostic != nullptr) {
        (void)outDiagnostic->TryAssign(StringView("GLES3 device created"));
    }
    return Result<Unique<Gles3Device>>::Success(std::move(device));
}

Gles3StateCacheStats Gles3Device::GetStateCacheStats() const noexcept {
    return m_impl != nullptr ? m_impl->stats : Gles3StateCacheStats{};
}

u32 Gles3Device::LastUnpackAlignment() const noexcept {
    return m_impl != nullptr ? m_impl->lastUnpackAlignment : 4u;
}

i32 Gles3Device::LastViewportGlY() const noexcept {
    return m_impl != nullptr ? m_impl->lastViewportGlY : 0;
}

i32 Gles3Device::LastScissorGlY() const noexcept {
    return m_impl != nullptr ? m_impl->lastScissorGlY : 0;
}

StringView Gles3Device::LastDiagnostic() const noexcept {
    return m_impl != nullptr ? m_impl->lastDiagnostic.View() : StringView();
}

void Gles3Device::InvalidateStateCache() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    m_impl->cache.valid = false;
    m_impl->cache.viewportSet = false;
    m_impl->cache.scissorEnabled = false;
    m_impl->stats.invalidations += 1u;
}

Result<void> Gles3Device::SuspendSurface() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidState, "device not initialized"));
    }
    if (IsLost()) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "device is lost"));
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode && m_impl->eglDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(m_impl->eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (m_impl->eglSurface != EGL_NO_SURFACE) {
            eglDestroySurface(m_impl->eglDisplay, m_impl->eglSurface);
            m_impl->eglSurface = EGL_NO_SURFACE;
        }
    }
#endif
    m_contextInfo.surfaceSuspended = true;
    m_contextInfo.surfaceWidth = 0;
    m_contextInfo.surfaceHeight = 0;
    InvalidateStateCache();
    return Result<void>::Success();
}

Result<void> Gles3Device::ResumeSurface(void* nativeWindow, u32 width, u32 height) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidState, "device not initialized"));
    }
    if (IsLost()) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "device is lost"));
    }
    constexpr u32 kMaxEglInt = static_cast<u32>(INT32_MAX);
    if (width > kMaxEglInt || height > kMaxEglInt) {
        return Result<void>::Failure(
                MakeGles3Error(ErrorCode::InvalidArgument, "GLES3 surface extent exceeds EGLint bounds"));
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        if (m_impl->eglDisplay == EGL_NO_DISPLAY || m_impl->eglContext == EGL_NO_CONTEXT) {
            return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "EGL context unavailable"));
        }
        if (m_impl->eglSurface != EGL_NO_SURFACE) {
            eglMakeCurrent(m_impl->eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroySurface(m_impl->eglDisplay, m_impl->eglSurface);
            m_impl->eglSurface = EGL_NO_SURFACE;
        }
        if (nativeWindow != nullptr) {
            m_contextInfo.isPbuffer = false;
            m_impl->eglSurface = eglCreateWindowSurface(
                    m_impl->eglDisplay, m_impl->eglConfig,
                    static_cast<EGLNativeWindowType>(nativeWindow), nullptr);
        } else {
            m_contextInfo.isPbuffer = true;
            const EGLint pbAttribs[] = {
                EGL_WIDTH, static_cast<EGLint>(width > 0 ? width : 1u),
                EGL_HEIGHT, static_cast<EGLint>(height > 0 ? height : 1u),
                EGL_NONE,
            };
            m_impl->eglSurface = eglCreatePbufferSurface(m_impl->eglDisplay, m_impl->eglConfig, pbAttribs);
        }
        if (m_impl->eglSurface == EGL_NO_SURFACE) {
            const EGLint err = eglGetError();
            if (err == EGL_CONTEXT_LOST) {
                NotifyExternalContextLost();
                return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "EGL_CONTEXT_LOST on resume"));
            }
            return Result<void>::Failure(MakeGles3Error(ErrorCode::InternalError, "eglCreateSurface failed on resume"));
        }
        if (eglMakeCurrent(m_impl->eglDisplay, m_impl->eglSurface, m_impl->eglSurface, m_impl->eglContext) != EGL_TRUE) {
            const EGLint err = eglGetError();
            if (err == EGL_CONTEXT_LOST) {
                NotifyExternalContextLost();
                return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "EGL_CONTEXT_LOST on makeCurrent"));
            }
            return Result<void>::Failure(MakeGles3Error(ErrorCode::InternalError, "eglMakeCurrent failed on resume"));
        }
        if (!m_contextInfo.isPbuffer) {
            eglSwapInterval(m_impl->eglDisplay, static_cast<EGLint>(m_impl->swapInterval));
        }
        EGLint surfW = 0;
        EGLint surfH = 0;
        eglQuerySurface(m_impl->eglDisplay, m_impl->eglSurface, EGL_WIDTH, &surfW);
        eglQuerySurface(m_impl->eglDisplay, m_impl->eglSurface, EGL_HEIGHT, &surfH);
        m_contextInfo.surfaceWidth = surfW > 0 ? static_cast<u32>(surfW) : width;
        m_contextInfo.surfaceHeight = surfH > 0 ? static_cast<u32>(surfH) : height;
        glBindVertexArray(m_impl->sharedVao);
    } else
#endif
    {
        m_contextInfo.isPbuffer = (nativeWindow == nullptr);
        m_contextInfo.surfaceWidth = width;
        m_contextInfo.surfaceHeight = height;
    }
    m_contextInfo.surfaceSuspended = (m_contextInfo.surfaceWidth == 0 || m_contextInfo.surfaceHeight == 0);
    InvalidateStateCache();
    return Result<void>::Success();
}

Result<void> Gles3Device::ResizeSurface(u32 width, u32 height) noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidState, "device not initialized"));
    }
    if (IsLost()) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "device is lost"));
    }
    constexpr u32 kMaxEglInt = static_cast<u32>(INT32_MAX);
    if (width > kMaxEglInt || height > kMaxEglInt) {
        return Result<void>::Failure(
                MakeGles3Error(ErrorCode::InvalidArgument, "GLES3 surface extent exceeds EGLint bounds"));
    }
    if (width == 0 || height == 0) {
        m_contextInfo.surfaceWidth = 0;
        m_contextInfo.surfaceHeight = 0;
        m_contextInfo.surfaceSuspended = true;
        InvalidateStateCache();
        return Result<void>::Success();
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode && m_impl->eglDisplay != EGL_NO_DISPLAY && m_impl->eglSurface != EGL_NO_SURFACE) {
        EGLint surfW = 0;
        EGLint surfH = 0;
        eglQuerySurface(m_impl->eglDisplay, m_impl->eglSurface, EGL_WIDTH, &surfW);
        eglQuerySurface(m_impl->eglDisplay, m_impl->eglSurface, EGL_HEIGHT, &surfH);
        m_contextInfo.surfaceWidth = surfW > 0 ? static_cast<u32>(surfW) : width;
        m_contextInfo.surfaceHeight = surfH > 0 ? static_cast<u32>(surfH) : height;
    } else
#endif
    {
        m_contextInfo.surfaceWidth = width;
        m_contextInfo.surfaceHeight = height;
    }
    m_contextInfo.surfaceSuspended = false;
    InvalidateStateCache();
    return Result<void>::Success();
}

void Gles3Device::NotifyExternalContextLost() noexcept {
    m_contextInfo.contextLost = true;
    m_contextInfo.surfaceSuspended = true;
    MarkDeviceLost(ErrorCode::DeviceLost);
    if (m_impl != nullptr) {
        m_impl->SetDiagnostic("EGL_CONTEXT_LOST detected; device marked lost");
        InvalidateStateCache();
    }
}

Result<BufferHandle> Gles3Device::CreateBuffer(const BufferDesc& desc) {
    auto baseRes = DeviceBase::CreateBuffer(desc);
    if (!baseRes) {
        return baseRes;
    }
    const BufferHandle handle = baseRes.Value();
    auto normRes = GetBufferDesc(handle);
    if (!normRes) {
        (void)DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(normRes.GetError());
    }

    detail::BufferEntry entry{handle.value, 0, normRes.Value().size, normRes.Value().usage,
                              Array<u8>(m_impl->allocator)};
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        GLuint id = 0;
        glGenBuffers(1, &id);
        if (id == 0) {
            (void)DestroyBuffer(handle);
            return Result<BufferHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "glGenBuffers failed"));
        }
        const GLenum target = BufferTargetForUsage(entry.usage);
        glBindBuffer(target, id);
        const GLenum glUsage =
                HasUsage(entry.usage, BufferUsage::MapWrite) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
        glBufferData(target, static_cast<GLsizeiptr>(entry.size), nullptr, glUsage);
        glBindBuffer(target, 0);
        entry.glId = id;
    } else
#endif
    {
        entry.glId = m_impl->nextMockId++;
        if (entry.size > 0 && entry.size <= (16u * 1024u * 1024u)) {
            if (!ResizeZeroBytes(entry.mockBytes, static_cast<size_t>(entry.size))) {
                (void)DestroyBuffer(handle);
                return Result<BufferHandle>::Failure(
                        MakeGles3Error(ErrorCode::OutOfMemory, "mock buffer allocation failed"));
            }
        }
    }

    if (!AppendTo(m_impl->buffers, std::move(entry))) {
#if defined(__ANDROID__)
        if (!m_impl->mockMode && entry.glId != 0) {
            GLuint id = entry.glId;
            glDeleteBuffers(1, &id);
        }
#endif
        (void)DestroyBuffer(handle);
        return Result<BufferHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "buffer table growth failed"));
    }
    return baseRes;
}

Result<void> Gles3Device::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) {
    if (!data.IsEmpty() && data.Data() == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "null GLES3 upload"));
    }
    // glBufferSubData consumes its source synchronously. A second staging
    // allocation in the CPU ring would impose a second, smaller frame budget.
    auto baseRes = ValidateAndTrackDirectBufferWrite(buffer, offset, data.Size());
    if (!baseRes) {
        return baseRes;
    }
    detail::BufferEntry* entry = m_impl->FindBuffer(buffer.value);
    if (entry == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidHandle, "buffer backend record missing"));
    }
    if (data.Size() == 0) {
        return Result<void>::Success();
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const GLenum target = BufferTargetForUsage(entry->usage);
        glBindBuffer(target, entry->glId);
        glBufferSubData(target, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.Size()), data.Data());
        glBindBuffer(target, 0);
        if (glGetError() != GL_NO_ERROR) {
            NotifyExternalContextLost();
            return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "GLES3 buffer write failed"));
        }
    } else
#endif
    {
        if (offset + data.Size() <= entry->mockBytes.Size()) {
            memcpy(entry->mockBytes.Data() + offset, data.Data(), data.Size());
        }
    }
    m_impl->stats.bufferUploads += 1u;
    return Result<void>::Success();
}

Result<TextureHandle> Gles3Device::CreateTexture(const TextureDesc& desc) {
    auto baseRes = DeviceBase::CreateTexture(desc);
    if (!baseRes) {
        return baseRes;
    }
    const TextureHandle handle = baseRes.Value();
    auto normRes = GetTextureDesc(handle);
    if (!normRes) {
        (void)DestroyTexture(handle);
        return Result<TextureHandle>::Failure(normRes.GetError());
    }
    const NormalizedTextureDesc norm = normRes.Value();

    detail::TextureEntry entry{handle.value, 0, norm, Array<u8>(m_impl->allocator)};
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const GlFormatSpec fmt = TranslateFormat(norm.format);
        if (!fmt.valid) {
            (void)DestroyTexture(handle);
            return Result<TextureHandle>::Failure(
                    MakeGles3Error(ErrorCode::UnsupportedPlatform, "texture format unsupported in GLES3"));
        }
        GLuint id = 0;
        glGenTextures(1, &id);
        if (id == 0) {
            (void)DestroyTexture(handle);
            return Result<TextureHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "glGenTextures failed"));
        }
        glBindTexture(GL_TEXTURE_2D, id);
        glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(norm.mipLevels), fmt.internalFormat,
                       static_cast<GLsizei>(norm.extent.width), static_cast<GLsizei>(norm.extent.height));
        glBindTexture(GL_TEXTURE_2D, 0);
        entry.glId = id;
    } else
#endif
    {
        entry.glId = m_impl->nextMockId++;
        const FormatInfo fi = GetFormatInfo(norm.format);
        const u64 byteSize = static_cast<u64>(norm.extent.width) * static_cast<u64>(norm.extent.height) *
                             static_cast<u64>(fi.bytesPerBlock > 0 ? fi.bytesPerBlock : 4u);
        if (byteSize > 0 && byteSize <= (8u * 1024u * 1024u)) {
            if (!ResizeZeroBytes(entry.mockPixels, static_cast<size_t>(byteSize))) {
                (void)DestroyTexture(handle);
                return Result<TextureHandle>::Failure(
                        MakeGles3Error(ErrorCode::OutOfMemory, "mock texture allocation failed"));
            }
        }
    }

    if (!AppendTo(m_impl->textures, std::move(entry))) {
#if defined(__ANDROID__)
        if (!m_impl->mockMode && entry.glId != 0) {
            GLuint id = entry.glId;
            glDeleteTextures(1, &id);
        }
#endif
        (void)DestroyTexture(handle);
        return Result<TextureHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "texture table growth failed"));
    }
    return baseRes;
}

Result<void> Gles3Device::WriteTexturePixels(const Gles3TextureUpload& upload, Span<const u8> data) noexcept {
    if (auto op = EnsureOperational(); !op) {
        return op;
    }
    detail::TextureEntry* entry = m_impl->FindTexture(upload.texture.value);
    if (entry == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidHandle, "invalid texture handle"));
    }
    if (upload.mipLevel >= entry->desc.mipLevels || upload.mipLevel >= 32u || upload.arrayLayer != 0u) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "invalid texture upload level"));
    }
    const u32 mipW = entry->desc.extent.width >> upload.mipLevel;
    const u32 mipH = entry->desc.extent.height >> upload.mipLevel;
    const u32 extentW = mipW != 0 ? mipW : 1;
    const u32 extentH = mipH != 0 ? mipH : 1;
    const u32 w = upload.width > 0 ? upload.width : extentW;
    const u32 h = upload.height > 0 ? upload.height : extentH;
    constexpr u32 kMaxGlInt = static_cast<u32>(INT32_MAX);
    if (upload.originX >= extentW || upload.originY >= extentH ||
        upload.originX > kMaxGlInt || upload.originY > kMaxGlInt ||
        w > kMaxGlInt || h > kMaxGlInt ||
        w > extentW - upload.originX || h > extentH - upload.originY) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "texture upload exceeds bounds"));
    }
    const FormatInfo fi = GetFormatInfo(entry->desc.format);
    const u32 bpp = fi.bytesPerBlock > 0 ? static_cast<u32>(fi.bytesPerBlock) : 4u;
    const u64 tightRowBytes = static_cast<u64>(w) * static_cast<u64>(bpp);
    if (upload.bytesPerRow == 0u && tightRowBytes > static_cast<u64>(UINT32_MAX)) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "invalid texture row layout"));
    }
    const u64 rowBytes = upload.bytesPerRow > 0u ? static_cast<u64>(upload.bytesPerRow) : tightRowBytes;
    if (rowBytes == 0u || (rowBytes % static_cast<u64>(bpp)) != 0u ||
        (rowBytes / static_cast<u64>(bpp)) > static_cast<u64>(INT32_MAX) || data.Data() == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "invalid texture row layout"));
    }
    if (rowBytes < tightRowBytes) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::BufferTooSmall, "texture upload data too small"));
    }
    const u64 precedingRows = static_cast<u64>(h - 1u);
    if (precedingRows > 0u && rowBytes > (UINT64_MAX - tightRowBytes) / precedingRows) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "texture upload size overflow"));
    }
    const u64 needed = rowBytes * precedingRows + tightRowBytes;
    if (static_cast<u64>(data.Size()) < needed) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::BufferTooSmall, "texture upload data too small"));
    }
    const u32 align = ComputeUnpackAlignment(rowBytes);
    m_impl->lastUnpackAlignment = align;

#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const GlFormatSpec fmt = TranslateFormat(entry->desc.format);
        glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(align));
        glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(rowBytes / static_cast<u64>(bpp)));
        glBindTexture(GL_TEXTURE_2D, entry->glId);
        glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(upload.mipLevel), static_cast<GLint>(upload.originX),
                        static_cast<GLint>(upload.originY), static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                        fmt.format, fmt.type, data.Data());
        glBindTexture(GL_TEXTURE_2D, 0);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (glGetError() != GL_NO_ERROR) {
            NotifyExternalContextLost();
            return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "GLES3 texture write failed"));
        }
    } else
#endif
    {
        const u64 fullTextureBytes = static_cast<u64>(entry->desc.extent.width) *
                                     static_cast<u64>(entry->desc.extent.height) * static_cast<u64>(bpp);
        if (upload.mipLevel == 0u && static_cast<u64>(entry->mockPixels.Size()) >= fullTextureBytes) {
            const u64 dstStride = static_cast<u64>(entry->desc.extent.width) * static_cast<u64>(bpp);
            for (u32 y = 0u; y < h; ++y) {
                const u64 dstOff = static_cast<u64>(upload.originY + y) * dstStride +
                                   static_cast<u64>(upload.originX) * static_cast<u64>(bpp);
                const u64 srcOff = static_cast<u64>(y) * rowBytes;
                memcpy(entry->mockPixels.Data() + static_cast<size_t>(dstOff),
                       data.Data() + static_cast<size_t>(srcOff), static_cast<size_t>(tightRowBytes));
            }
        }
    }
    entry->directRows = false;
    entry->presentWrite = 0;
    RecordCommittedTextureWrite(upload.texture, upload.mipLevel, upload.arrayLayer, TextureAspect::Color,
                                Origin3D{upload.originX, upload.originY, 0u}, Extent3D{w, h, 1u});
    m_impl->stats.textureUploads += 1u;
    return Result<void>::Success();
}

Result<void> Gles3Device::ReadTextureRGBA8TopLeft(TextureHandle texture, u32 mipLevel,
                                                  Span<u8> outRGBA8) noexcept {
    if (auto op = EnsureOperational(); !op) {
        return op;
    }
    detail::TextureEntry* entry = m_impl->FindTexture(texture.value);
    if (entry == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidHandle, "invalid texture handle"));
    }
    if (entry->desc.format != Format::RGBA8Unorm && entry->desc.format != Format::RGBA8Srgb) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "readback requires RGBA8 texture"));
    }
    if (mipLevel >= entry->desc.mipLevels || mipLevel >= kGles3MaxTextureMipLevels) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "invalid readback mip level"));
    }
    const u32 mipW = entry->desc.extent.width >> mipLevel;
    const u32 mipH = entry->desc.extent.height >> mipLevel;
    const u32 w = mipW != 0u ? mipW : 1u;
    const u32 h = mipH != 0u ? mipH : 1u;
    constexpr u32 kMaxGlInt = static_cast<u32>(INT32_MAX);
    if (w > kMaxGlInt || h > kMaxGlInt) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "readback extent exceeds GL bounds"));
    }
    const u64 expected64 = static_cast<u64>(w) * static_cast<u64>(h) * 4u;
    if (expected64 > static_cast<u64>(SIZE_MAX) || static_cast<u64>(outRGBA8.Size()) < expected64) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::BufferTooSmall, "readback buffer too small"));
    }
    if (outRGBA8.Data() == nullptr) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "readback buffer is null"));
    }
    const size_t expected = static_cast<size_t>(expected64);

#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        GLuint tmpFbo = 0;
        glGenFramebuffers(1, &tmpFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, tmpFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, entry->glId,
                               static_cast<GLint>(mipLevel));
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteFramebuffers(1, &tmpFbo);
            return Result<void>::Failure(MakeGles3Error(ErrorCode::InternalError, "readback FBO incomplete"));
        }
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE,
                     outRGBA8.Data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &tmpFbo);
        if (glGetError() != GL_NO_ERROR) {
            return Result<void>::Failure(MakeGles3Error(ErrorCode::InternalError, "GLES3 readback failed"));
        }
        if (!entry->directRows) {
            return Result<void>::Success();
        }
        const size_t rowBytes = static_cast<size_t>(w) * 4u;
        Array<u8> tmpRow(m_impl->allocator);
        if (!ResizeZeroBytes(tmpRow, rowBytes)) {
            return Result<void>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "row flip buffer failed"));
        }
        for (u32 y = 0; y < h / 2u; ++y) {
            u8* top = outRGBA8.Data() + static_cast<size_t>(y) * rowBytes;
            u8* bot = outRGBA8.Data() + static_cast<size_t>(h - 1u - y) * rowBytes;
            memcpy(tmpRow.Data(), top, rowBytes);
            memcpy(top, bot, rowBytes);
            memcpy(bot, tmpRow.Data(), rowBytes);
        }
        return Result<void>::Success();
    }
#endif
    if (mipLevel != 0u) {
        return Result<void>::Failure(
                MakeGles3Error(ErrorCode::UnsupportedPlatform, "mock GLES3 readback supports mip level 0 only"));
    }
    if (entry->mockPixels.Size() >= expected) {
        memcpy(outRGBA8.Data(), entry->mockPixels.Data(), expected);
    }
    return Result<void>::Success();
}

Result<SamplerHandle> Gles3Device::CreateSampler(const SamplerDesc& desc) {
    auto baseRes = DeviceBase::CreateSampler(desc);
    if (!baseRes) {
        return baseRes;
    }
    if (m_impl->FindSampler(baseRes.Value().value) != nullptr) {
        return baseRes;
    }
    NormalizedSamplerDesc norm{};
    (void)NormalizeSamplerDesc(desc, norm);
    detail::SamplerEntry entry{baseRes.Value().value, 0, norm};
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        GLuint id = 0;
        glGenSamplers(1, &id);
        if (id == 0) {
            (void)DestroySampler(baseRes.Value());
            return Result<SamplerHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "glGenSamplers failed"));
        }
        glSamplerParameteri(id, GL_TEXTURE_MIN_FILTER,
                            static_cast<GLint>(TranslateMinFilter(norm.minFilter, norm.mipmapFilter)));
        glSamplerParameteri(id, GL_TEXTURE_MAG_FILTER,
                            norm.magFilter == FilterMode::Linear ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(id, GL_TEXTURE_WRAP_S, static_cast<GLint>(TranslateAddressMode(norm.addressU)));
        glSamplerParameteri(id, GL_TEXTURE_WRAP_T, static_cast<GLint>(TranslateAddressMode(norm.addressV)));
        glSamplerParameteri(id, GL_TEXTURE_WRAP_R, static_cast<GLint>(TranslateAddressMode(norm.addressW)));
        if (norm.compareEnabled) {
            glSamplerParameteri(id, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            glSamplerParameteri(id, GL_TEXTURE_COMPARE_FUNC, static_cast<GLint>(TranslateCompareOp(norm.compare)));
        }
        entry.glId = id;
    } else
#endif
    {
        entry.glId = m_impl->nextMockId++;
    }
    if (!AppendCopyTo(m_impl->samplers, entry)) {
#if defined(__ANDROID__)
        if (!m_impl->mockMode && entry.glId != 0) {
            GLuint id = entry.glId;
            glDeleteSamplers(1, &id);
        }
#endif
        (void)DestroySampler(baseRes.Value());
        return Result<SamplerHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "sampler table growth failed"));
    }
    return baseRes;
}

Result<ShaderModuleHandle> Gles3Device::CreateShaderModule(const ShaderModuleDesc& desc) {
    if (desc.source.IsEmpty()) {
        m_impl->SetDiagnostic("shader source is empty");
        return Result<ShaderModuleHandle>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "shader source empty"));
    }
    const char* srcPtr = desc.source.Data();
    const size_t srcLen = desc.source.Size();
    bool hasVersion300 = false;
    if (srcLen >= 15u) {
        for (size_t i = 0; i + 15u <= srcLen; ++i) {
            if (memcmp(srcPtr + i, "#version 300 es", 15u) == 0) {
                hasVersion300 = true;
                break;
            }
        }
    }
    if (!hasVersion300) {
        m_impl->SetDiagnostic("GLES3 shader requires '#version 300 es'");
        return Result<ShaderModuleHandle>::Failure(
                MakeGles3Error(ErrorCode::CompileFailed, "GLES3 shader missing '#version 300 es'"));
    }
    if (m_impl->mockMode) {
        for (size_t i = 0; i + 12u <= srcLen; ++i) {
            if (memcmp(srcPtr + i, "SYNTAX_ERROR", 12u) == 0) {
                m_impl->SetDiagnostic("GLES3 shader compile error: SYNTAX_ERROR token");
                return Result<ShaderModuleHandle>::Failure(
                        MakeGles3Error(ErrorCode::CompileFailed, "GLES3 shader compile error"));
            }
        }
    }

    auto baseRes = DeviceBase::CreateShaderModule(desc);
    if (!baseRes) {
        return baseRes;
    }
    const ShaderModuleHandle handle = baseRes.Value();
    detail::ShaderEntry entry{handle.value, 0, desc.stage, String(m_impl->allocator)};
    if (!entry.source.TryAssign(desc.source)) {
        (void)DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "shader source copy failed"));
    }

#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const GLenum glStage = (desc.stage == ShaderStage::Vertex) ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
        const GLuint sh = glCreateShader(glStage);
        if (sh == 0) {
            (void)DestroyShaderModule(handle);
            return Result<ShaderModuleHandle>::Failure(MakeGles3Error(ErrorCode::InternalError, "glCreateShader failed"));
        }
        const GLchar* ptr = entry.source.Data();
        const GLint len = static_cast<GLint>(entry.source.Size());
        glShaderSource(sh, 1, &ptr, &len);
        glCompileShader(sh);
        GLint compiled = GL_FALSE;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &compiled);
        if (compiled != GL_TRUE) {
            char logBuf[512] = {};
            GLsizei written = 0;
            glGetShaderInfoLog(sh, static_cast<GLsizei>(sizeof(logBuf) - 1u), &written, logBuf);
            m_impl->SetDiagnostic(written > 0 ? logBuf : "glCompileShader failed");
            glDeleteShader(sh);
            (void)DestroyShaderModule(handle);
            return Result<ShaderModuleHandle>::Failure(
                    MakeGles3Error(ErrorCode::CompileFailed, "GLES3 shader compilation failed"));
        }
        entry.glId = sh;
    } else
#endif
    {
        entry.glId = m_impl->nextMockId++;
    }

    if (!AppendTo(m_impl->shaders, std::move(entry))) {
#if defined(__ANDROID__)
        if (!m_impl->mockMode && entry.glId != 0) {
            glDeleteShader(entry.glId);
        }
#endif
        (void)DestroyShaderModule(handle);
        return Result<ShaderModuleHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "shader table growth failed"));
    }
    return baseRes;
}

Result<RenderPipelineHandle> Gles3Device::CreateRenderPipeline(const RenderPipelineDesc& desc) {
    detail::ShaderEntry* vs = m_impl->FindShader(desc.vertexShader.value);
    detail::ShaderEntry* fs = m_impl->FindShader(desc.fragmentShader.value);
    if (vs == nullptr || fs == nullptr) {
        return Result<RenderPipelineHandle>::Failure(
                MakeGles3Error(ErrorCode::InvalidHandle, "pipeline shader module not found"));
    }
    auto baseRes = DeviceBase::CreateRenderPipeline(desc);
    if (!baseRes) {
        return baseRes;
    }
    const RenderPipelineHandle handle = baseRes.Value();
    auto infoRes = GetRenderPipelineInfo(handle);
    if (!infoRes) {
        (void)DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(infoRes.GetError());
    }

    detail::PipelineEntry entry{
        handle.value,
        0,
        desc.primitive,
        desc.depthStencil,
        desc.colorTargets.Size() > 0 ? desc.colorTargets[0].blend : BlendState{},
        desc.colorTargets.Size() > 0 ? desc.colorTargets[0].writeMask : static_cast<u8>(0x0F),
        Array<NormalizedVertexBuffer>(m_impl->allocator),
        Array<NormalizedVertexAttribute>(m_impl->allocator),
        desc.programDesc != nullptr && desc.programDesc->outputOrientation == PipelineOutputOrientation::OffscreenFbo,
        false,
    };
    for (size_t i = 0; i < infoRes.Value()->vertexBuffers.Size(); ++i) {
        const auto& vb = infoRes.Value()->vertexBuffers.Data()[i];
        if (vb.perInstance) {
            entry.hasPerInstanceSlot = true;
        }
        if (!AppendCopyTo(entry.vertexBuffers, vb)) {
            (void)DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "vb copy failed"));
        }
    }
    if (entry.offscreen) {
        entry.primitive.frontFace = entry.primitive.frontFace == FrontFace::Clockwise ?
                FrontFace::CounterClockwise : FrontFace::Clockwise;
    }
    for (size_t i = 0; i < infoRes.Value()->vertexAttributes.Size(); ++i) {
        if (!AppendCopyTo(entry.vertexAttributes, infoRes.Value()->vertexAttributes.Data()[i])) {
            (void)DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(MakeGles3Error(ErrorCode::OutOfMemory, "va copy failed"));
        }
    }

#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const GLuint prog = glCreateProgram();
        if (prog == 0) {
            (void)DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(
                    MakeGles3Error(ErrorCode::InternalError, "glCreateProgram failed"));
        }
        glAttachShader(prog, vs->glId);
        glAttachShader(prog, fs->glId);
        glLinkProgram(prog);
        GLint linked = GL_FALSE;
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
        if (linked != GL_TRUE) {
            char logBuf[512] = {};
            GLsizei written = 0;
            glGetProgramInfoLog(prog, static_cast<GLsizei>(sizeof(logBuf) - 1u), &written, logBuf);
            m_impl->SetDiagnostic(written > 0 ? logBuf : "glLinkProgram failed");
            glDeleteProgram(prog);
            (void)DestroyRenderPipeline(handle);
            return Result<RenderPipelineHandle>::Failure(
                    MakeGles3Error(ErrorCode::CompileFailed, "GLES3 program link failed"));
        }
        if (infoRes.Value()->hasProgramDesc) {
            glUseProgram(prog);
            const bool mapped = BindProgramInterface(prog, infoRes.Value()->programDesc, m_contextInfo);
            glUseProgram(0);
            m_impl->cache.valid = false;
            if (glGetError() != GL_NO_ERROR || !mapped) {
                glDeleteProgram(prog);
                (void)DestroyRenderPipeline(handle);
                m_impl->SetDiagnostic("GLES3 linked uniforms do not match package");
                return Result<RenderPipelineHandle>::Failure(
                        MakeGles3Error(ErrorCode::CompileFailed, "GLES3 program mapping failed"));
            }
        }
        entry.glProgram = prog;
    } else
#endif
    {
        entry.glProgram = m_impl->nextMockId++;
    }

    if (!AppendTo(m_impl->pipelines, std::move(entry))) {
#if defined(__ANDROID__)
        if (!m_impl->mockMode && entry.glProgram != 0) {
            glDeleteProgram(entry.glProgram);
        }
#endif
        (void)DestroyRenderPipeline(handle);
        return Result<RenderPipelineHandle>::Failure(
                MakeGles3Error(ErrorCode::OutOfMemory, "pipeline table growth failed"));
    }
    return baseRes;
}

Result<SubmissionToken> Gles3Device::Submit(const CommandBuffer& commandBuffer) {
    if (auto op = EnsureOperational(); !op) {
        return Result<SubmissionToken>::Failure(op.GetError());
    }
    if (!commandBuffer.IsSealed()) {
        return Result<SubmissionToken>::Failure(
                MakeGles3Error(ErrorCode::InvalidState, "command buffer is not sealed"));
    }
    if (commandBuffer.FormatVersion() != kCommandStreamFormatVersion) {
        return Result<SubmissionToken>::Failure(
                MakeGles3Error(ErrorCode::UnsupportedPlatform, "command stream format version mismatch"));
    }
    if (commandBuffer.DeviceEpoch() != GetEpoch()) {
        return Result<SubmissionToken>::Failure(
                MakeGles3Error(ErrorCode::CrossContext, "command buffer device epoch mismatch"));
    }
    if (m_contextInfo.surfaceSuspended) {
        return Result<SubmissionToken>::Failure(MakeGles3Error(ErrorCode::SurfaceLost, "surface is suspended"));
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode && m_impl->count == detail::Impl::kFenceCount) {
        Poll();
        if (IsLost() || m_impl->count == detail::Impl::kFenceCount) {
            return Result<SubmissionToken>::Failure(
                    MakeGles3Error(IsLost() ? ErrorCode::DeviceLost : ErrorCode::InvalidState, "GLES3 queue full"));
        }
    }
#endif

    // Full-stream structural, barrier-cursor, and backend-handle pre-validation
    // before issuing any GLES3 or mock state writes.
    struct PreflightContext {
        detail::Impl* impl = nullptr;
        const detail::PipelineEntry* first = nullptr;
    };
    PreflightContext preflightCtx{m_impl};
    auto preflightRecord = [](void* user, const CommandRecordView& rec, const CommandOpSpec&) noexcept -> Result<void> {
        auto* ctx = static_cast<PreflightContext*>(user);
        auto& first = ctx->first;
        if (rec.op == CommandOp::BeginRenderPass) {
            first = nullptr;
        }
        if (rec.op == CommandOp::SetBindGroup) {
            CommandSetBindGroupPayload p{};
            if (!rec.ReadPayload(p) || p.dynamicOffsetCount != 0u || first == nullptr) {
                return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument,
                        "GLES3 requires a pipeline and static binding offsets"));
            }
        }
        if (rec.op == CommandOp::SetPipeline) {
            CommandSetPipelinePayload p{};
            if (!rec.ReadPayload(p) || ctx->impl->FindPipeline(p.pipeline.value) == nullptr) {
                return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidHandle, "pipeline missing in backend"));
            }
            const auto* pipeline = ctx->impl->FindPipeline(p.pipeline.value);
            if (first != nullptr && first->offscreen != pipeline->offscreen) {
                return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "mixed GLES3 orientations"));
            }
            first = pipeline;
        }
        if (rec.op == CommandOp::Draw) {
            CommandDrawPayload p{};
            if (!rec.ReadPayload(p) || p.firstInstance != 0u) {
                return Result<void>::Failure(
                        MakeGles3Error(ErrorCode::UnsupportedPlatform, "GLES3 does not support non-zero firstInstance"));
            }
        }
        if (rec.op == CommandOp::DrawIndexed) {
            CommandDrawIndexedPayload p{};
            if (!rec.ReadPayload(p) || p.baseVertex != 0 || p.firstInstance != 0u) {
                return Result<void>::Failure(MakeGles3Error(ErrorCode::UnsupportedPlatform,
                                                            "GLES3 does not support non-zero baseVertex or firstInstance"));
            }
        }
        return Result<void>::Success();
    };
    const CommandStreamValidationResult streamCheck =
            ValidateCommandStream(commandBuffer.Bytes(), commandBuffer.CommandCount(), commandBuffer.Barriers().Size(),
                                  preflightRecord, &preflightCtx);
    if (!streamCheck.ok) {
        return Result<SubmissionToken>::Failure(Error{streamCheck.code, StringView("RHI.GLES3"),
                                                      streamCheck.messageView,
                                                      static_cast<u32>(streamCheck.byteOffset)});
    }
    SubmissionToken candidate{};
    const Result<void> prepared = PrepareSubmission(commandBuffer, candidate);
    if (prepared.IsErr()) {
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }

    const Span<const Barrier> barriers = commandBuffer.Barriers();
    // A failed replay does not publish its candidate. That value can be reused
    // by the next Submit, so no texture may retain it after a failed prefix.
    struct ReplayGuard {
        Gles3Device& device;
        const CommandBuffer& stream;
        u64 candidate;
        u32 executed = 0;
        bool success = false;
        ~ReplayGuard() noexcept {
            if (!success && !device.IsLost()) {
                auto& textures = device.m_impl->textures;
                for (size_t i = 0; i < textures.Size(); ++i) {
                    if (textures.Data()[i].presentWrite == candidate) {
                        textures.Data()[i].presentWrite = 0;
                    }
                }
                device.MarkPartialExecutionFailure(stream, executed);
                device.InvalidateStateCache();
            }
        }
    } guard{*this, commandBuffer, candidate.value};
    u32 barrierCursor = 0;
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    detail::PipelineEntry* activePipeline = nullptr;
    bool offscreen = false;
#if defined(__ANDROID__)
    const OwnedPipelineProgramDesc* mapping = nullptr;
#endif
    BufferHandle vertexBuffers[kDefaultMaxVertexBuffers]{};
#if defined(__ANDROID__)
    u64 vertexOffsets[kDefaultMaxVertexBuffers]{};
#endif
    BufferHandle indexBuffer{};
    u64 indexOffset = 0;
    IndexFormat indexFormat = IndexFormat::Uint16;
    u32 activePassHeight = m_contextInfo.surfaceHeight > 0 ? m_contextInfo.surfaceHeight : 1u;

    auto bindVertexAttributes = [&]() {
#if defined(__ANDROID__)
        if (!m_impl->mockMode) {
            glBindVertexArray(m_impl->sharedVao);
        }
#endif
        u32 nextEnabledMask = 0u;
        u32 nextDivisorMask = 0u;
        for (size_t i = 0; i < activePipeline->vertexAttributes.Size(); ++i) {
            const auto& attr = activePipeline->vertexAttributes.Data()[i];
            if (attr.bufferSlot >= kDefaultMaxVertexBuffers) {
                continue;
            }
            detail::BufferEntry* vb = m_impl->FindBuffer(vertexBuffers[attr.bufferSlot].value);
            if (vb == nullptr) {
                continue;
            }
            u64 stride = 0;
            bool perInst = false;
            for (size_t b = 0; b < activePipeline->vertexBuffers.Size(); ++b) {
                if (activePipeline->vertexBuffers.Data()[b].slot == attr.bufferSlot) {
                    stride = activePipeline->vertexBuffers.Data()[b].stride;
                    perInst = activePipeline->vertexBuffers.Data()[b].perInstance;
                    break;
                }
            }
            if (attr.location < 32u) {
                nextEnabledMask |= (1u << attr.location);
                if (perInst) {
                    nextDivisorMask |= (1u << attr.location);
                }
            }
#if defined(__ANDROID__)
            if (!m_impl->mockMode) {
                const GlVertexFormatSpec fmt = TranslateVertexFormat(attr.format);
                if (!fmt.valid) {
                    continue;
                }
                glBindBuffer(GL_ARRAY_BUFFER, vb->glId);
                glEnableVertexAttribArray(attr.location);
                const uintptr_t ptrOff = static_cast<uintptr_t>(vertexOffsets[attr.bufferSlot] + attr.offset);
                if (fmt.integer) {
                    glVertexAttribIPointer(attr.location, static_cast<GLint>(attr.componentCount), fmt.type,
                                           static_cast<GLsizei>(stride), reinterpret_cast<const void*>(ptrOff));
                } else {
                    glVertexAttribPointer(attr.location, static_cast<GLint>(attr.componentCount), fmt.type,
                                          fmt.normalized, static_cast<GLsizei>(stride),
                                          reinterpret_cast<const void*>(ptrOff));
                }
                glVertexAttribDivisor(attr.location, perInst ? 1u : 0u);
            }
#else
            (void)stride;
#endif
        }
        u32 staleMask = m_impl->enabledAttribMask & ~nextEnabledMask;
        u32 staleDivisorMask = m_impl->instancedDivisorMask & ~nextDivisorMask;
        for (u32 loc = 0; (staleMask != 0u || staleDivisorMask != 0u) && loc < 32u; ++loc) {
            const u32 bit = 1u << loc;
            if ((staleDivisorMask & bit) != 0u) {
#if defined(__ANDROID__)
                if (!m_impl->mockMode) {
                    glVertexAttribDivisor(loc, 0u);
                }
#endif
                staleDivisorMask &= ~bit;
            }
            if ((staleMask & bit) != 0u) {
#if defined(__ANDROID__)
                if (!m_impl->mockMode) {
                    glVertexAttribDivisor(loc, 0u);
                    glDisableVertexAttribArray(loc);
                }
#endif
                staleMask &= ~bit;
            }
        }
        m_impl->enabledAttribMask = nextEnabledMask;
        m_impl->instancedDivisorMask = nextDivisorMask;
    };

    while (reader.Next(rec)) {
        ++guard.executed;
        switch (rec.op) {
            case CommandOp::BeginRenderPass: {
                const auto* p = rec.TryAs<CommandBeginRenderPassPayload>();
                if (p == nullptr) {
                    return Result<SubmissionToken>::Failure(
                            MakeGles3Error(ErrorCode::InvalidArgument, "malformed BeginRenderPass"));
                }
                u32 passW = m_contextInfo.surfaceWidth > 0 ? m_contextInfo.surfaceWidth : 1u;
                u32 passH = m_contextInfo.surfaceHeight > 0 ? m_contextInfo.surfaceHeight : 1u;
                if (p->colorCount > 0 && p->colorAttachments[0].view.IsValid()) {
                    auto texRes = GetTextureViewTexture(p->colorAttachments[0].view);
                    if (texRes) {
                        auto tdRes = GetTextureDesc(texRes.Value());
                        if (tdRes) {
                            passW = tdRes.Value().extent.width;
                            passH = tdRes.Value().extent.height;
                        }
                    }
                }
                activePassHeight = passH;
                activePipeline = nullptr;
                // The viewport/scissor may precede SetPipeline. Preflight has
                // already established a single orientation for the whole pass.
                offscreen = false;
                CommandStreamReader scan = reader;
                CommandRecordView next{};
                while (scan.Next(next) && next.op != CommandOp::EndRenderPass) {
                    if (const auto* set = next.op == CommandOp::SetPipeline ?
                                next.TryAs<CommandSetPipelinePayload>() : nullptr) {
                        offscreen = m_impl->FindPipeline(set->pipeline.value)->offscreen;
                        break;
                    }
                }
                for (u32 c = 0; c < p->colorCount; ++c) {
                    const auto& color = p->colorAttachments[c];
                    const auto tex = GetTextureViewTexture(color.view);
                    auto* target = tex ? m_impl->FindTexture(tex.Value().value) : nullptr;
                    if (target == nullptr) {
                        return Result<SubmissionToken>::Failure(
                                MakeGles3Error(ErrorCode::InvalidHandle, "missing GLES3 color target"));
                    }
                    target->directRows = !offscreen;
                    target->presentWrite = color.storeOp == StoreOp::Store ? candidate.value : 0u;
                }
                m_impl->cache.scissorEnabled = false;

                detail::FboCacheEntry* cached = nullptr;
                for (size_t i = 0; i < m_impl->fbos.Size(); ++i) {
                    auto& e = m_impl->fbos.Data()[i];
                    if (e.colorCount == p->colorCount &&
                        e.depthViewHandle == (p->hasDepth ? p->depthAttachment.view.value : 0u)) {
                        bool same = true;
                        for (u32 c = 0; c < p->colorCount; ++c) {
                            if (e.colorViewHandles[c] != p->colorAttachments[c].view.value) {
                                same = false;
                                break;
                            }
                        }
                        if (same) {
                            cached = &e;
                            break;
                        }
                    }
                }
                if (cached == nullptr) {
                    detail::FboCacheEntry nf{};
                    nf.colorCount = p->colorCount;
                    for (u32 c = 0; c < p->colorCount && c < kMaxRenderPassColorAttachments; ++c) {
                        nf.colorViewHandles[c] = p->colorAttachments[c].view.value;
                    }
                    nf.depthViewHandle = p->hasDepth ? p->depthAttachment.view.value : 0u;
                    nf.width = passW;
                    nf.height = passH;
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        GLuint fbo = 0;
                        glGenFramebuffers(1, &fbo);
                        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                        GLenum drawBufs[kMaxRenderPassColorAttachments]{};
                        for (u32 c = 0; c < p->colorCount && c < kMaxRenderPassColorAttachments; ++c) {
                            auto texRes = GetTextureViewTexture(p->colorAttachments[c].view);
                            if (texRes) {
                                detail::TextureEntry* te = m_impl->FindTexture(texRes.Value().value);
                                if (te != nullptr) {
                                    glFramebufferTexture2D(GL_FRAMEBUFFER,
                                                           static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c),
                                                           GL_TEXTURE_2D, te->glId, 0);
                                }
                            }
                            drawBufs[c] = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + c);
                        }
                        if (p->colorCount > 0) {
                            glDrawBuffers(static_cast<GLsizei>(p->colorCount), drawBufs);
                        }
                        if (p->hasDepth && p->depthAttachment.view.IsValid()) {
                            auto dTexRes = GetTextureViewTexture(p->depthAttachment.view);
                            if (dTexRes) {
                                detail::TextureEntry* de = m_impl->FindTexture(dTexRes.Value().value);
                                if (de != nullptr) {
                                    const GlFormatSpec df = TranslateFormat(de->desc.format);
                                    const GLenum attach =
                                            df.stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
                                    glFramebufferTexture2D(GL_FRAMEBUFFER, attach, GL_TEXTURE_2D, de->glId, 0);
                                }
                            }
                        }
                        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                            glBindFramebuffer(GL_FRAMEBUFFER, 0);
                            glDeleteFramebuffers(1, &fbo);
                            return Result<SubmissionToken>::Failure(
                                    MakeGles3Error(ErrorCode::InternalError, "GLES3 FBO incomplete"));
                        }
                        nf.glFbo = fbo;
                    } else
#endif
                    {
                        nf.glFbo = m_impl->nextMockId++;
                    }
                    if (!AppendCopyTo(m_impl->fbos, nf)) {
#if defined(__ANDROID__)
                        if (!m_impl->mockMode) {
                            glDeleteFramebuffers(1, &nf.glFbo);
                        }
#endif
                        return Result<SubmissionToken>::Failure(
                                MakeGles3Error(ErrorCode::OutOfMemory, "FBO cache growth failed"));
                    }
                    cached = &m_impl->fbos.Data()[m_impl->fbos.Size() - 1u];
                }

#if defined(__ANDROID__)
                if (!m_impl->mockMode) {
                    glBindFramebuffer(GL_FRAMEBUFFER, cached->glFbo);
                    glDisable(GL_SCISSOR_TEST);
                    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    glDepthMask(GL_TRUE);
                    for (u32 c = 0; c < p->colorCount && c < kMaxRenderPassColorAttachments; ++c) {
                        if (p->colorAttachments[c].loadOp == LoadOp::Clear) {
                            const float col[4] = {p->colorAttachments[c].clearValue.r,
                                                  p->colorAttachments[c].clearValue.g,
                                                  p->colorAttachments[c].clearValue.b,
                                                  p->colorAttachments[c].clearValue.a};
                            glClearBufferfv(GL_COLOR, static_cast<GLint>(c), col);
                        }
                    }
                    if (p->hasDepth && p->depthAttachment.depthLoadOp == LoadOp::Clear) {
                        const float d = p->depthAttachment.depthClearValue;
                        glClearBufferfv(GL_DEPTH, 0, &d);
                    }
                    if (m_impl->cache.valid) {
                        const u8 mask = m_impl->cache.colorWriteMask;
                        glColorMask(mask & 1u, (mask >> 1) & 1u, (mask >> 2) & 1u, (mask >> 3) & 1u);
                        glDepthMask(m_impl->cache.depth.depthWriteEnabled ? GL_TRUE : GL_FALSE);
                    }
                }
#endif
                m_impl->stats.fboBinds += 1u;
                break;
            }
            case CommandOp::EndRenderPass: {
#if defined(__ANDROID__)
                if (!m_impl->mockMode) {
                    glBindFramebuffer(GL_FRAMEBUFFER, 0);
                }
#endif
                break;
            }
            case CommandOp::SetPipeline: {
                const auto* p = rec.TryAs<CommandSetPipelinePayload>();
                if (p == nullptr) {
                    return Result<SubmissionToken>::Failure(
                            MakeGles3Error(ErrorCode::InvalidArgument, "malformed SetPipeline"));
                }
                activePipeline = m_impl->FindPipeline(p->pipeline.value);
#if defined(__ANDROID__)
                const auto info = GetRenderPipelineInfo(p->pipeline);
                mapping = info && info.Value()->hasProgramDesc ? &info.Value()->programDesc : nullptr;
#endif
                if (activePipeline == nullptr) {
                    return Result<SubmissionToken>::Failure(
                            MakeGles3Error(ErrorCode::InvalidHandle, "pipeline missing in backend"));
                }
                if (!m_impl->cache.valid || m_impl->cache.activeProgram != activePipeline->glProgram) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        glUseProgram(activePipeline->glProgram);
                    }
#endif
                    m_impl->cache.activeProgram = activePipeline->glProgram;
                    m_impl->stats.programApplies += 1u;
                } else {
                    m_impl->stats.programSkips += 1u;
                }

                if (!m_impl->cache.valid || !BlendStateEqual(m_impl->cache.blend, activePipeline->blend) ||
                    m_impl->cache.colorWriteMask != activePipeline->colorWriteMask) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        if (activePipeline->blend.enabled) {
                            glEnable(GL_BLEND);
                            glBlendFuncSeparate(TranslateBlendFactor(activePipeline->blend.color.srcFactor),
                                                TranslateBlendFactor(activePipeline->blend.color.dstFactor),
                                                TranslateBlendFactor(activePipeline->blend.alpha.srcFactor),
                                                TranslateBlendFactor(activePipeline->blend.alpha.dstFactor));
                            glBlendEquationSeparate(TranslateBlendOp(activePipeline->blend.color.operation),
                                                    TranslateBlendOp(activePipeline->blend.alpha.operation));
                        } else {
                            glDisable(GL_BLEND);
                        }
                        const u8 m = activePipeline->colorWriteMask;
                        glColorMask((m & 1u) != 0, (m & 2u) != 0, (m & 4u) != 0, (m & 8u) != 0);
                    }
#endif
                    m_impl->cache.blend = activePipeline->blend;
                    m_impl->cache.colorWriteMask = activePipeline->colorWriteMask;
                    m_impl->stats.blendApplies += 1u;
                } else {
                    m_impl->stats.blendSkips += 1u;
                }

                if (!m_impl->cache.valid || !DepthStateEqual(m_impl->cache.depth, activePipeline->depthStencil)) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        if (activePipeline->depthStencil.format != Format::Undefined) {
                            glEnable(GL_DEPTH_TEST);
                            glDepthMask(activePipeline->depthStencil.depthWriteEnabled ? GL_TRUE : GL_FALSE);
                            glDepthFunc(TranslateCompareOp(activePipeline->depthStencil.depthCompare));
                        } else {
                            glDisable(GL_DEPTH_TEST);
                            glDepthMask(GL_FALSE);
                        }
                    }
#endif
                    m_impl->cache.depth = activePipeline->depthStencil;
                    m_impl->stats.depthApplies += 1u;
                } else {
                    m_impl->stats.depthSkips += 1u;
                }

                if (!m_impl->cache.valid || !PrimitiveStateEqual(m_impl->cache.primitive, activePipeline->primitive)) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        if (activePipeline->primitive.cullMode == CullMode::None) {
                            glDisable(GL_CULL_FACE);
                        } else {
                            glEnable(GL_CULL_FACE);
                            glCullFace(activePipeline->primitive.cullMode == CullMode::Front ? GL_FRONT : GL_BACK);
                        }
                        glFrontFace(activePipeline->primitive.frontFace == FrontFace::Clockwise ? GL_CW : GL_CCW);
                    }
#endif
                    m_impl->cache.primitive = activePipeline->primitive;
                    m_impl->stats.cullApplies += 1u;
                } else {
                    m_impl->stats.cullSkips += 1u;
                }
                m_impl->cache.valid = true;
                break;
            }
            case CommandOp::SetBindGroup: {
                const auto* p = rec.TryAs<CommandSetBindGroupPayload>();
                if (p == nullptr) {
                    return Result<SubmissionToken>::Failure(
                            MakeGles3Error(ErrorCode::InvalidArgument, "malformed SetBindGroup"));
                }
#if defined(__ANDROID__)
                if (!m_impl->mockMode) {
                    auto entriesRes = GetBindGroupEntries(p->bindGroup);
                    if (entriesRes) {
                        u32 uboSlot = p->group * 4u;
                        u32 texUnit = p->group * 4u;
                        const auto& entries = *entriesRes.Value();
                        for (size_t i = 0; i < entries.Size(); ++i) {
                            const auto& r = entries.Data()[i].resource;
                            if (mapping != nullptr) {
                                const u32 binding = entries.Data()[i].binding;
                                if (r.kind == BindGroupResource::Kind::Buffer) {
                                    for (size_t u = 0; u < mapping->uniformBlocks.Size(); ++u) {
                                        const auto& block = mapping->uniformBlocks.Data()[u];
                                        if (block.group != p->group || block.binding != binding) {
                                            continue;
                                        }
                                        const auto* buffer = m_impl->FindBuffer(r.handle);
                                        if (buffer == nullptr || r.offset > buffer->size ||
                                            buffer->size - r.offset < block.byteSize ||
                                            (r.size != 0u && r.size < block.byteSize)) {
                                            return Result<SubmissionToken>::Failure(MakeGles3Error(
                                                    ErrorCode::InvalidArgument, "GLES3 short uniform block"));
                                        }
                                        glBindBufferRange(GL_UNIFORM_BUFFER, block.bindingPoint, buffer->glId,
                                                          static_cast<GLintptr>(r.offset), block.byteSize);
                                    }
                                } else {
                                    for (size_t j = 0; j < mapping->combinedSamplers.Size(); ++j) {
                                        const auto& pair = mapping->combinedSamplers.Data()[j];
                                        if (r.kind == BindGroupResource::Kind::TextureView &&
                                            pair.imageGroup == p->group && pair.imageBinding == binding) {
                                            const auto tex = GetTextureViewTexture(TextureViewHandle(r.handle));
                                            const auto* image = tex ? m_impl->FindTexture(tex.Value().value) : nullptr;
                                            if (image == nullptr) {
                                                return Result<SubmissionToken>::Failure(MakeGles3Error(
                                                        ErrorCode::InvalidHandle, "missing GLES3 image"));
                                            }
                                            glActiveTexture(GL_TEXTURE0 + pair.textureUnit);
                                            glBindTexture(GL_TEXTURE_2D, image->glId);
                                        } else if (r.kind == BindGroupResource::Kind::Sampler &&
                                                   pair.samplerGroup == p->group && pair.samplerBinding == binding) {
                                            const auto* sampler = m_impl->FindSampler(r.handle);
                                            if (sampler == nullptr) {
                                                return Result<SubmissionToken>::Failure(MakeGles3Error(
                                                        ErrorCode::InvalidHandle, "missing GLES3 sampler"));
                                            }
                                            glBindSampler(pair.textureUnit, sampler->glId);
                                        }
                                    }
                                }
                                continue;
                            }
                            if (r.kind == BindGroupResource::Kind::Buffer) {
                                detail::BufferEntry* be = m_impl->FindBuffer(r.handle);
                                if (be != nullptr) {
                                    const u64 sz = (r.size == UINT64_MAX || r.size == 0) ? (be->size - r.offset) : r.size;
                                    glBindBufferRange(GL_UNIFORM_BUFFER, uboSlot++, be->glId,
                                                      static_cast<GLintptr>(r.offset), static_cast<GLsizeiptr>(sz));
                                }
                            } else if (r.kind == BindGroupResource::Kind::TextureView) {
                                auto texRes = GetTextureViewTexture(TextureViewHandle(r.handle));
                                if (texRes) {
                                    detail::TextureEntry* te = m_impl->FindTexture(texRes.Value().value);
                                    if (te != nullptr) {
                                        glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + texUnit));
                                        glBindTexture(GL_TEXTURE_2D, te->glId);
                                        ++texUnit;
                                    }
                                }
                            } else if (r.kind == BindGroupResource::Kind::Sampler) {
                                detail::SamplerEntry* se = m_impl->FindSampler(r.handle);
                                if (se != nullptr && texUnit > 0) {
                                    glBindSampler(texUnit - 1u, se->glId);
                                }
                            }
                        }
                    }
                }
#endif
                break;
            }
            case CommandOp::SetVertexBuffer: {
                const auto* p = rec.TryAs<CommandSetVertexBufferPayload>();
                if (p != nullptr && p->slot < kDefaultMaxVertexBuffers) {
                    vertexBuffers[p->slot] = p->buffer;
#if defined(__ANDROID__)
                    vertexOffsets[p->slot] = p->offset;
#endif
                }
                break;
            }
            case CommandOp::SetIndexBuffer: {
                const auto* p = rec.TryAs<CommandSetIndexBufferPayload>();
                if (p != nullptr) {
                    indexBuffer = p->buffer;
                    indexOffset = p->offset;
                    indexFormat = p->format;
                }
                break;
            }
            case CommandOp::SetViewport: {
                const auto* p = rec.TryAs<CommandSetViewportPayload>();
                if (p != nullptr) {
                    const i32 vx = static_cast<i32>(p->viewport.x);
                    const i32 vw = static_cast<i32>(p->viewport.width);
                    const i32 vh = static_cast<i32>(p->viewport.height);
                    const i32 vy = offscreen ? static_cast<i32>(p->viewport.y) :
                            static_cast<i32>(activePassHeight) - static_cast<i32>(p->viewport.y) - vh;
                    m_impl->lastViewportGlY = vy;
                    if (!m_impl->cache.viewportSet || m_impl->cache.vpX != vx || m_impl->cache.vpY != vy ||
                        m_impl->cache.vpW != vw || m_impl->cache.vpH != vh ||
                        m_impl->cache.vpMinD != p->viewport.minDepth || m_impl->cache.vpMaxD != p->viewport.maxDepth) {
#if defined(__ANDROID__)
                        if (!m_impl->mockMode) {
                            glViewport(vx, vy, vw, vh);
                            glDepthRangef(p->viewport.minDepth, p->viewport.maxDepth);
                        }
#endif
                        m_impl->cache.viewportSet = true;
                        m_impl->cache.vpX = vx;
                        m_impl->cache.vpY = vy;
                        m_impl->cache.vpW = vw;
                        m_impl->cache.vpH = vh;
                        m_impl->cache.vpMinD = p->viewport.minDepth;
                        m_impl->cache.vpMaxD = p->viewport.maxDepth;
                        m_impl->stats.viewportApplies += 1u;
                    } else {
                        m_impl->stats.viewportSkips += 1u;
                    }
                }
                break;
            }
            case CommandOp::SetScissor: {
                const auto* p = rec.TryAs<CommandSetScissorPayload>();
                if (p != nullptr) {
                    const i32 sx = p->scissor.x;
                    const i32 sw = static_cast<i32>(p->scissor.width);
                    const i32 sh = static_cast<i32>(p->scissor.height);
                    const i32 sy = offscreen ? p->scissor.y : static_cast<i32>(activePassHeight) - p->scissor.y - sh;
                    m_impl->lastScissorGlY = sy;
                    if (!m_impl->cache.scissorEnabled || m_impl->cache.scX != sx || m_impl->cache.scY != sy ||
                        m_impl->cache.scW != sw || m_impl->cache.scH != sh) {
#if defined(__ANDROID__)
                        if (!m_impl->mockMode) {
                            glEnable(GL_SCISSOR_TEST);
                            glScissor(sx, sy, sw, sh);
                        }
#endif
                        m_impl->cache.scissorEnabled = true;
                        m_impl->cache.scX = sx;
                        m_impl->cache.scY = sy;
                        m_impl->cache.scW = sw;
                        m_impl->cache.scH = sh;
                        m_impl->stats.scissorApplies += 1u;
                    } else {
                        m_impl->stats.scissorSkips += 1u;
                    }
                }
                break;
            }
            case CommandOp::Draw: {
                const auto* p = rec.TryAs<CommandDrawPayload>();
                if (p != nullptr && activePipeline != nullptr) {
                    const DrawDispatchKind dispatch =
                            SelectDrawDispatchByLayout(activePipeline->hasPerInstanceSlot, p->vertexCount,
                                                       p->instanceCount);
                    if (dispatch == DrawDispatchKind::SkipZero) {
                        break;
                    }
                    bindVertexAttributes();
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        const GLenum mode = TranslateTopology(activePipeline->primitive.topology);
                        if (dispatch == DrawDispatchKind::Instanced) {
                            glDrawArraysInstanced(mode, static_cast<GLint>(p->firstVertex),
                                                  static_cast<GLsizei>(p->vertexCount),
                                                  static_cast<GLsizei>(p->instanceCount));
                        } else {
                            glDrawArrays(mode, static_cast<GLint>(p->firstVertex), static_cast<GLsizei>(p->vertexCount));
                        }
                    }
#endif
                    m_impl->stats.drawCalls += 1u;
                }
                break;
            }
            case CommandOp::DrawIndexed: {
                const auto* p = rec.TryAs<CommandDrawIndexedPayload>();
                if (p != nullptr && activePipeline != nullptr) {
                    const DrawDispatchKind dispatch =
                            SelectDrawDispatchByLayout(activePipeline->hasPerInstanceSlot, p->indexCount,
                                                       p->instanceCount);
                    if (dispatch == DrawDispatchKind::SkipZero) {
                        break;
                    }
                    bindVertexAttributes();
#if defined(__ANDROID__)
                    if (!m_impl->mockMode) {
                        detail::BufferEntry* ib = m_impl->FindBuffer(indexBuffer.value);
                        if (ib != nullptr) {
                            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib->glId);
                            const GLenum idxType = (indexFormat == IndexFormat::Uint32) ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
                            const u64 elemSize = (indexFormat == IndexFormat::Uint32) ? 4u : 2u;
                            const uintptr_t byteOff = static_cast<uintptr_t>(indexOffset + p->firstIndex * elemSize);
                            const GLenum mode = TranslateTopology(activePipeline->primitive.topology);
                            if (dispatch == DrawDispatchKind::Instanced) {
                                glDrawElementsInstanced(mode, static_cast<GLsizei>(p->indexCount), idxType,
                                                        reinterpret_cast<const void*>(byteOff),
                                                        static_cast<GLsizei>(p->instanceCount));
                            } else {
                                glDrawElements(mode, static_cast<GLsizei>(p->indexCount), idxType,
                                               reinterpret_cast<const void*>(byteOff));
                            }
                        }
                    }
#else
                    (void)indexBuffer;
                    (void)indexOffset;
                    (void)indexFormat;
#endif
                    m_impl->stats.drawIndexedCalls += 1u;
                }
                break;
            }
            case CommandOp::CopyBufferToBuffer: {
                const auto* p = rec.TryAs<CommandCopyBufferToBufferPayload>();
                if (p != nullptr) {
                    detail::BufferEntry* src = m_impl->FindBuffer(p->source.value);
                    detail::BufferEntry* dst = m_impl->FindBuffer(p->destination.value);
                    if (src != nullptr && dst != nullptr) {
#if defined(__ANDROID__)
                        if (!m_impl->mockMode) {
                            glBindBuffer(GL_COPY_READ_BUFFER, src->glId);
                            glBindBuffer(GL_COPY_WRITE_BUFFER, dst->glId);
                            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER,
                                                static_cast<GLintptr>(p->sourceOffset),
                                                static_cast<GLintptr>(p->destinationOffset),
                                                static_cast<GLsizeiptr>(p->size));
                            glBindBuffer(GL_COPY_READ_BUFFER, 0);
                            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
                        } else
#endif
                        {
                            if (p->sourceOffset + p->size <= src->mockBytes.Size() &&
                                p->destinationOffset + p->size <= dst->mockBytes.Size()) {
                                memcpy(dst->mockBytes.Data() + p->destinationOffset,
                                       src->mockBytes.Data() + p->sourceOffset, static_cast<size_t>(p->size));
                            }
                        }
                        m_impl->stats.copyBufferCalls += 1u;
                    }
                }
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                const auto* p = rec.TryAs<CommandCopyBufferToTexturePayload>();
                if (p != nullptr) {
                    detail::BufferEntry* src = m_impl->FindBuffer(p->buffer.value);
                    detail::TextureEntry* dst = m_impl->FindTexture(p->texture.value);
                    if (src != nullptr && dst != nullptr) {
                        const FormatInfo fi = GetFormatInfo(dst->desc.format);
                        const u32 bpp = fi.bytesPerBlock > 0 ? static_cast<u32>(fi.bytesPerBlock) : 4u;
                        const u32 rowBytes = p->bytesPerRow > 0 ? p->bytesPerRow : (p->extent.width * bpp);
                        if (rowBytes % bpp != 0u) {
                            return Result<SubmissionToken>::Failure(
                                    MakeGles3Error(ErrorCode::InvalidArgument, "invalid GLES3 copy row pitch"));
                        }
                        dst->directRows = false;
                        dst->presentWrite = 0;
                        m_impl->lastUnpackAlignment = ComputeUnpackAlignment(rowBytes);
#if defined(__ANDROID__)
                        if (!m_impl->mockMode) {
                            const GlFormatSpec fmt = TranslateFormat(dst->desc.format);
                            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, src->glId);
                            glPixelStorei(GL_UNPACK_ALIGNMENT, static_cast<GLint>(m_impl->lastUnpackAlignment));
                            glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(rowBytes / bpp));
                            glBindTexture(GL_TEXTURE_2D, dst->glId);
                            glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(p->mipLevel),
                                            static_cast<GLint>(p->origin.x), static_cast<GLint>(p->origin.y),
                                            static_cast<GLsizei>(p->extent.width), static_cast<GLsizei>(p->extent.height),
                                            fmt.format, fmt.type,
                                            reinterpret_cast<const void*>(static_cast<uintptr_t>(p->bufferOffset)));
                            glBindTexture(GL_TEXTURE_2D, 0);
                            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                        } else
#endif
                        {
                            const u64 copyBytes = static_cast<u64>(rowBytes) * (p->extent.height - 1u) +
                                    static_cast<u64>(p->extent.width) * bpp;
                            if (p->bufferOffset + copyBytes <= src->mockBytes.Size()) {
                                Gles3TextureUpload up{};
                                up.texture = p->texture;
                                up.mipLevel = p->mipLevel;
                                up.originX = p->origin.x;
                                up.originY = p->origin.y;
                                up.width = p->extent.width;
                                up.height = p->extent.height;
                                up.bytesPerRow = rowBytes;
                                const auto written = WriteTexturePixels(
                                        up, Span<const u8>(src->mockBytes.Data() + p->bufferOffset,
                                                           static_cast<size_t>(copyBytes)));
                                if (!written) {
                                    return Result<SubmissionToken>::Failure(written.GetError());
                                }
                            }
                        }
                        m_impl->stats.copyTextureCalls += 1u;
                    }
                }
                break;
            }
            case CommandOp::Barriers: {
                const auto* p = rec.TryAs<CommandBarriersPayload>();
                if (p == nullptr || p->count == 0u || static_cast<size_t>(p->first) > barriers.Size() ||
                    static_cast<size_t>(p->count) > barriers.Size() - static_cast<size_t>(p->first) ||
                    p->first != barrierCursor) {
                    return Result<SubmissionToken>::Failure(MakeGles3Error(
                            ErrorCode::InvalidArgument, "invalid in-stream barrier range",
                            static_cast<u32>(rec.byteOffset)));
                }
                barrierCursor += p->count;
                break;
            }
            default:
                return Result<SubmissionToken>::Failure(MakeGles3Error(
                        ErrorCode::InvalidArgument, "unknown command opcode", static_cast<u32>(rec.byteOffset)));
        }
    }

#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();
        if (glGetError() != GL_NO_ERROR || fence == nullptr) {
            if (fence != nullptr) {
                glDeleteSync(fence);
            }
            MarkPartialExecutionFailure(commandBuffer, commandBuffer.CommandCount());
            NotifyExternalContextLost();
            m_impl->SetDiagnostic("GLES3 command execution or fence creation failed");
            return Result<SubmissionToken>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "GLES3 submit failed"));
        }
        const u32 tail = (m_impl->head + m_impl->count) % detail::Impl::kFenceCount;
        m_impl->pending[tail] = {fence, candidate.value};
        ++m_impl->count;
    }
#endif
    guard.success = true;
    return Result<SubmissionToken>::Success(PublishSubmission(commandBuffer, candidate));
}

void Gles3Device::Poll() noexcept {
    if (IsLost() || m_contextInfo.surfaceSuspended) {
        return;
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        while (m_impl->count != 0u) {
            const auto& next = m_impl->pending[m_impl->head];
            const GLenum status = glClientWaitSync(next.fence, 0, 0);
            if (status == GL_TIMEOUT_EXPIRED) {
                break;
            }
            if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED) {
                NotifyExternalContextLost();
                return;
            }
            SetCompletedSubmissionValue(next.value);
            m_impl->DropHead();
        }
    } else
#endif
    {
        SetCompletedSubmissionValue(LastSubmittedToken().value);
    }
    DeviceBase::Poll();
}

Result<SwapchainImage> Gles3Device::AcquireNextImage(SwapchainHandle swapchain) {
    auto image = DeviceBase::AcquireNextImage(swapchain);
    if (image) {
        auto* texture = m_impl->FindTexture(image.Value().texture.value);
        if (texture != nullptr) {
            texture->acquiredAfter = LastSubmittedToken().value;
        }
    }
    return image;
}

Result<void> Gles3Device::WaitIdle() {
    if (auto op = EnsureOperational(); !op) {
        return op;
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        if (eglGetCurrentContext() != m_impl->eglContext) {
            return Result<void>::Failure(MakeGles3Error(ErrorCode::SurfaceLost, "EGL context is not current"));
        }
        glFinish();
        if (glGetError() != GL_NO_ERROR) {
            NotifyExternalContextLost();
            return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "GLES3 finish failed"));
        }
        while (m_impl->count != 0u) {
            m_impl->DropHead();
        }
    }
#endif
    return DeviceBase::WaitIdle();
}

Result<void> Gles3Device::Present(SwapchainHandle swapchain, const SwapchainImage& image, SubmissionToken token) {
    if (auto op = EnsureOperational(); !op) {
        return op;
    }
    if (m_contextInfo.surfaceSuspended) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidState, "surface is suspended"));
    }
    auto* texture = m_impl->FindTexture(image.texture.value);
    if (!texture || texture->desc.format != Format::RGBA8Unorm ||
        !HasUsage(texture->desc.usage, TextureUsage::Present)) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidHandle, "invalid GLES3 swapchain texture"));
    }
    if (token.value <= texture->acquiredAfter || texture->presentWrite != token.value ||
        IsResourceContentsInvalidated(ResourceKind::Texture, image.texture.value)) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::InvalidArgument, "token did not render this image"));
    }
    // Validate the epoch, image, acquisition and submission before touching GL.
    // The image is consumed here. Driver failures below require surface recovery.
    if (const auto result = DeviceBase::Present(swapchain, image, token); !result) {
        return result;
    }
    if (texture->desc.extent.width != m_contextInfo.surfaceWidth ||
        texture->desc.extent.height != m_contextInfo.surfaceHeight) {
        return Result<void>::Failure(MakeGles3Error(ErrorCode::SurfaceLost, "swapchain extent changed"));
    }
#if defined(__ANDROID__)
    if (!m_impl->mockMode) {
        const EGLDisplay display = m_impl->eglDisplay;
        const EGLSurface surface = m_impl->eglSurface;
        if (display == EGL_NO_DISPLAY || surface == EGL_NO_SURFACE ||
            eglGetCurrentContext() != m_impl->eglContext || eglGetCurrentSurface(EGL_DRAW) != surface) {
            return Result<void>::Failure(MakeGles3Error(ErrorCode::SurfaceLost, "EGL window not current"));
        }
        const GLint w = static_cast<GLint>(texture->desc.extent.width);
        const GLint h = static_cast<GLint>(texture->desc.extent.height);
        if (m_impl->presentFbo == 0u) {
            glGenFramebuffers(1, &m_impl->presentFbo);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_impl->presentFbo);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture->glId, 0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        const bool ready = m_impl->presentFbo != 0u &&
                glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (ready) {
            glDisable(GL_SCISSOR_TEST);
            m_impl->cache.scissorEnabled = false;
            // Direct already has window orientation. Only row-zero-at-top
            // offscreen variants need a mirrored destination rectangle.
            glBlitFramebuffer(0, 0, w, h, 0, texture->directRows ? 0 : h,
                              w, texture->directRows ? h : 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        if (glGetError() != GL_NO_ERROR || !ready) {
            return Result<void>::Failure(MakeGles3Error(ErrorCode::SurfaceLost, "GLES3 window blit failed"));
        }
        if (!m_contextInfo.isPbuffer && eglSwapBuffers(display, surface) != EGL_TRUE) {
            const EGLint err = eglGetError();
            if (err == EGL_CONTEXT_LOST || err == EGL_BAD_CONTEXT) {
                NotifyExternalContextLost();
                return Result<void>::Failure(MakeGles3Error(ErrorCode::DeviceLost, "EGL_CONTEXT_LOST on present"));
            }
            return Result<void>::Failure(MakeGles3Error(ErrorCode::SurfaceLost, "eglSwapBuffers failed"));
        }
    }
#endif
    m_impl->stats.swapBuffersCalls += 1u;
    return Result<void>::Success();
}

void Gles3Device::OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept {
    (void)backendId;
    if (m_impl == nullptr) {
        return;
    }
    switch (kind) {
        case ResourceKind::Buffer: {
            for (size_t i = 0; i < m_impl->buffers.Size(); ++i) {
                if (m_impl->buffers.Data()[i].handleRaw == handleRaw) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode && m_impl->buffers.Data()[i].glId != 0) {
                        GLuint id = m_impl->buffers.Data()[i].glId;
                        glDeleteBuffers(1, &id);
                    }
#endif
                    const size_t last = m_impl->buffers.Size() - 1u;
                    if (i != last) {
                        m_impl->buffers.Data()[i] = std::move(m_impl->buffers.Data()[last]);
                    }
                    m_impl->buffers.PopBack();
                    return;
                }
            }
            break;
        }
        case ResourceKind::Texture: {
            m_impl->ClearFboCache();
            for (size_t i = 0; i < m_impl->textures.Size(); ++i) {
                if (m_impl->textures.Data()[i].handleRaw == handleRaw) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode && m_impl->textures.Data()[i].glId != 0) {
                        GLuint id = m_impl->textures.Data()[i].glId;
                        glDeleteTextures(1, &id);
                    }
#endif
                    const size_t last = m_impl->textures.Size() - 1u;
                    if (i != last) {
                        m_impl->textures.Data()[i] = std::move(m_impl->textures.Data()[last]);
                    }
                    m_impl->textures.PopBack();
                    return;
                }
            }
            break;
        }
        case ResourceKind::TextureView: {
            m_impl->ClearFboCache();
            break;
        }
        case ResourceKind::Sampler: {
            for (size_t i = 0; i < m_impl->samplers.Size(); ++i) {
                if (m_impl->samplers.Data()[i].handleRaw == handleRaw) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode && m_impl->samplers.Data()[i].glId != 0) {
                        GLuint id = m_impl->samplers.Data()[i].glId;
                        glDeleteSamplers(1, &id);
                    }
#endif
                    const size_t last = m_impl->samplers.Size() - 1u;
                    if (i != last) {
                        m_impl->samplers.Data()[i] = m_impl->samplers.Data()[last];
                    }
                    m_impl->samplers.PopBack();
                    return;
                }
            }
            break;
        }
        case ResourceKind::ShaderModule: {
            for (size_t i = 0; i < m_impl->shaders.Size(); ++i) {
                if (m_impl->shaders.Data()[i].handleRaw == handleRaw) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode && m_impl->shaders.Data()[i].glId != 0) {
                        glDeleteShader(m_impl->shaders.Data()[i].glId);
                    }
#endif
                    const size_t last = m_impl->shaders.Size() - 1u;
                    if (i != last) {
                        m_impl->shaders.Data()[i] = std::move(m_impl->shaders.Data()[last]);
                    }
                    m_impl->shaders.PopBack();
                    return;
                }
            }
            break;
        }
        case ResourceKind::RenderPipeline: {
            for (size_t i = 0; i < m_impl->pipelines.Size(); ++i) {
                if (m_impl->pipelines.Data()[i].handleRaw == handleRaw) {
#if defined(__ANDROID__)
                    if (!m_impl->mockMode && m_impl->pipelines.Data()[i].glProgram != 0) {
                        glDeleteProgram(m_impl->pipelines.Data()[i].glProgram);
                    }
#endif
                    if (m_impl->cache.activeProgram == m_impl->pipelines.Data()[i].glProgram) {
                        InvalidateStateCache();
                    }
                    const size_t last = m_impl->pipelines.Size() - 1u;
                    if (i != last) {
                        m_impl->pipelines.Data()[i] = std::move(m_impl->pipelines.Data()[last]);
                    }
                    m_impl->pipelines.PopBack();
                    return;
                }
            }
            break;
        }
        default:
            break;
    }
}

} // namespace nova::rhi::gles3
