#pragma once

#include "webgl2_device.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "text/string.hpp"

namespace nova::rhi::webgl2::detail {

inline constexpr rhi::u32 kGlContextLostWebgl = 0x9242u;
inline constexpr rhi::u32 kGlContextLostKhr = 0x0507u;

struct GlBufferEntry {
    rhi::u64 handleRaw = 0;
    rhi::u32 glBuffer = 0;
    rhi::u64 size = 0;
};

struct GlTextureEntry {
    rhi::u64 handleRaw = 0;
    rhi::u32 glTexture = 0;
    rhi::u32 glTarget = 0;
    rhi::u32 glInternalFormat = 0;
    rhi::u32 glFormat = 0;
    rhi::u32 glType = 0;
    rhi::u32 width = 0;
    rhi::u32 height = 0;
    rhi::u32 depth = 1;
    rhi::u32 arrayLayers = 1;
    rhi::u32 mipLevels = 1;
    rhi::u32 bytesPerPixel = 0;
    rhi::Format rhiFormat = rhi::Format::Undefined;
    bool isDepth = false;
    bool isStencil = false;
    bool colorRenderable = false;
};

struct GlSamplerEntry {
    rhi::u64 handleRaw = 0;
    rhi::u32 glSampler = 0;
};

struct GlShaderEntry {
    rhi::u64 handleRaw = 0;
    rhi::u32 glShader = 0;
    rhi::ShaderStage stage = rhi::ShaderStage::None;
};

struct GlSamplerUniform {
    char name[64] = {};
    rhi::i32 location = -1;
};

struct GlUniformBlock {
    char name[64] = {};
    rhi::u32 index = 0;
    rhi::u32 glBindingPoint = 0;
    rhi::u32 dataSize = 0;
};

struct GlPipelineEntry {
    rhi::u64 handleRaw = 0;
    rhi::u32 glProgram = 0;
    rhi::u32 topology = 0;
    rhi::u8 cullMode = 0;
    rhi::u8 frontFace = 0;
    rhi::u8 writeMask = 0x0F;
    rhi::BlendState blend{};
    rhi::Format depthFormat = rhi::Format::Undefined;
    bool depthWriteEnabled = false;
    rhi::CompareOp depthCompare = rhi::CompareOp::Always;
    rhi::u32 samplerUniformCount = 0;
    GlSamplerUniform samplerUniforms[16] = {};
    rhi::u32 blockCount = 0;
    GlUniformBlock blocks[8] = {};
    rhi::u32 integerAttribMask = 0;
};

struct GlFboAttachmentKey {
    rhi::u64 colorViews[4] = {0, 0, 0, 0};
    rhi::u32 colorCount = 0;
    rhi::u64 depthView = 0;

    [[nodiscard]] bool operator==(const GlFboAttachmentKey& other) const noexcept {
        if (colorCount != other.colorCount || depthView != other.depthView) {
            return false;
        }
        for (rhi::u32 i = 0; i < colorCount; ++i) {
            if (colorViews[i] != other.colorViews[i]) {
                return false;
            }
        }
        return true;
    }
};

struct GlFboEntry {
    GlFboAttachmentKey key{};
    rhi::u32 glFbo = 0;
    rhi::u32 width = 0;
    rhi::u32 height = 0;
};

struct GlInFlightSync {
    rhi::u64 submissionValue = 0;
    rhi::u32 epoch = 0;
    void* sync = nullptr;
};

inline constexpr size_t kMaxWebGL2InFlightSyncs = 256u;

struct GlStateCache {
    bool knownBlend = false;
    bool blendEnabled = false;
    rhi::u32 blendSrcRGB = 0;
    rhi::u32 blendDstRGB = 0;
    rhi::u32 blendSrcAlpha = 0;
    rhi::u32 blendDstAlpha = 0;
    rhi::u32 blendEqRGB = 0;
    rhi::u32 blendEqAlpha = 0;

    bool knownColorMask = false;
    rhi::u8 colorMask = 0x0F;

    bool knownDepthTest = false;
    bool depthTest = false;
    rhi::u32 depthFunc = 0;

    bool knownDepthMask = false;
    bool depthMask = true;

    bool knownCull = false;
    bool cullEnabled = false;
    rhi::u32 cullFace = 0;
    rhi::u32 frontFace = 0;

    bool knownScissor = false;
    bool scissorEnabled = false;
    rhi::i32 scissorX = 0;
    rhi::i32 scissorY = 0;
    rhi::i32 scissorW = 0;
    rhi::i32 scissorH = 0;

    bool knownViewport = false;
    rhi::i32 viewportX = 0;
    rhi::i32 viewportY = 0;
    rhi::i32 viewportW = 0;
    rhi::i32 viewportH = 0;
    float minDepth = 0.0f;
    float maxDepth = 1.0f;

    bool knownProgram = false;
    rhi::u32 program = 0;
    WebGL2StateCacheStats stats{};
};

struct BindingSnapshot {
    struct Entry {
        rhi::u32 group = 0;
        rhi::u32 binding = 0;
        rhi::BindingType type = rhi::BindingType::UniformBuffer;
        rhi::u32 count = 1;
        rhi::u32 textureUnit = 0;
        rhi::u32 uniformBlock = 0;
    };
    struct TextureBinding {
        rhi::u32 group = 0;
        rhi::u32 binding = 0;
        rhi::u32 unit = 0;
    };
    struct SamplerBinding {
        rhi::u32 group = 0;
        rhi::u32 binding = 0;
        rhi::u32 unit = 0;
    };
    struct UboBinding {
        rhi::u32 group = 0;
        rhi::u32 binding = 0;
        rhi::u32 blockPoint = 0;
    };

    rhi::u32 groupCount = 0;
    rhi::BindGroupLayoutHandle groupLayouts[4]{};
    Entry entries[32] = {};
    rhi::u32 entryCount = 0;
    TextureBinding textures[16] = {};
    rhi::u32 textureCount = 0;
    SamplerBinding samplers[16] = {};
    rhi::u32 samplerCount = 0;
    UboBinding ubos[8] = {};
    rhi::u32 uboCount = 0;
};

struct AttachmentInfo {
    rhi::TextureViewHandle view{};
    rhi::TextureHandle texture{};
    rhi::u32 glTexture = 0;
    rhi::u32 glTarget = 0;
    rhi::u32 glBaseMip = 0;
    rhi::Format format = rhi::Format::Undefined;
    rhi::u32 width = 0;
    rhi::u32 height = 0;
    bool depth = false;
    bool stencil = false;
};

struct DrawState {
    bool inPass = false;
    rhi::u32 fbo = 0;
    rhi::u32 targetWidth = 0;
    rhi::u32 targetHeight = 0;
    rhi::u32 colorCount = 0;
    rhi::Format colorFormats[4] = {};
    rhi::Format depthFormat = rhi::Format::Undefined;
    rhi::RenderPipelineHandle pipeline{};
    rhi::BindGroupHandle bindGroups[4]{};
    struct VertexBinding {
        rhi::BufferHandle handle{};
        rhi::u64 offset = 0;
        bool bound = false;
    };
    VertexBinding vertexBuffers[8]{};
    struct IndexBinding {
        rhi::BufferHandle handle{};
        rhi::u64 offset = 0;
        rhi::IndexFormat format = rhi::IndexFormat::Uint16;
        bool bound = false;
    };
    IndexBinding index{};
    rhi::ViewportRect viewport{};
    rhi::Rect2D scissor{};
    BindingSnapshot snapshot{};
};

template <typename T>
[[nodiscard]] inline bool PushBack(Array<T>& array, const T& value) noexcept {
    if (array.Size() >= array.Capacity()) {
        const size_t next = array.Capacity() == 0 ? 64u : array.Capacity() * 2u;
        if (!array.Reserve(next)) {
            return false;
        }
    }
    return array.TryPushBack(value);
}

template <typename T>
[[nodiscard]] inline T* FindByRaw(Array<T>& array, rhi::u64 raw) noexcept {
    for (size_t i = 0; i < array.Size(); ++i) {
        T* item = array.TryGet(i);
        if (item != nullptr && item->handleRaw == raw) {
            return item;
        }
    }
    return nullptr;
}

template <typename T>
[[nodiscard]] inline const T* FindByRaw(const Array<T>& array, rhi::u64 raw) noexcept {
    for (size_t i = 0; i < array.Size(); ++i) {
        const T* item = array.TryGet(i);
        if (item != nullptr && item->handleRaw == raw) {
            return item;
        }
    }
    return nullptr;
}

template <typename T>
inline void EraseAt(Array<T>& array, size_t index) noexcept {
    const size_t last = array.Size() - 1u;
    if (index != last) {
        *array.TryGet(index) = *array.TryGet(last);
    }
    array.PopBack();
}

struct Impl {
    AllocatorContext allocator;
    String lastDiagnostic;
    int contextHandle = 0;
    bool contextLost = false;
    bool runtimeReady = false;
    bool enableValidation = false;
    rhi::u32 lastUnpackAlignment = 4;
    rhi::u32 lastGlError = 0;
    rhi::u32 vao = 0;
    rhi::u32 tempFbo = 0;
    rhi::u32 boundFbo = 0;
    rhi::u32 enabledAttribMask = 0;
    Array<GlBufferEntry> buffers;
    Array<GlTextureEntry> textures;
    Array<GlSamplerEntry> samplers;
    Array<GlShaderEntry> shaders;
    Array<GlPipelineEntry> pipelines;
    Array<GlFboEntry> fbos;
    Array<GlInFlightSync> inFlightSyncs;
    GlStateCache state{};
    WebGL2SyncStats syncStats{};
    bool syncFaulted = false;
    rhi::u32 forcedFenceTimeoutPolls = 0;
    bool failNextFenceWait = false;
    bool failNextFenceCreate = false;
    bool failNextRestore = false;

    explicit Impl(AllocatorContext a) noexcept
        : allocator(a), lastDiagnostic(a), buffers(a), textures(a), samplers(a), shaders(a), pipelines(a), fbos(a),
          inFlightSyncs(a) {}

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
};

} // namespace nova::rhi::webgl2::detail

namespace nova::rhi::webgl2 {

using namespace detail;

#if defined(__EMSCRIPTEN__)
struct GlFormatMapping {
    bool supported = false;
    rhi::u32 internalFormat = 0;
    rhi::u32 format = 0;
    rhi::u32 type = 0;
    rhi::u32 components = 0;
    rhi::u32 bytesPerPixel = 0;
    bool depth = false;
    bool stencil = false;
    bool colorRenderable = false;
};

[[nodiscard]] bool MapGlFormat(rhi::Format format, GlFormatMapping& out) noexcept;
[[nodiscard]] rhi::u32 DrainGlError() noexcept;
void SetDiag(Impl& impl, const char* text) noexcept;
void SetDiagGlError(Impl& impl, const char* what, rhi::u32 glError) noexcept;
void SetDiagCompileFailure(Impl& impl, StringView source, const char* infoLog, bool linkFailure,
                           rhi::u32 glError) noexcept;
[[nodiscard]] bool InitializeGlRuntime(WebGL2Device& device, Impl& impl) noexcept;
void DestroyGlObjectsAndRuntime(Impl& impl) noexcept;
void ClearGlMapsWithoutDelete(Impl& impl) noexcept;
void ResetStateCache(Impl& impl, bool countInvalidation) noexcept;
void ApplyProgram(Impl& impl, rhi::u32 program) noexcept;
void ApplyBlendState(Impl& impl, const rhi::BlendState& blend, rhi::u8 writeMask) noexcept;
void ApplyDepthState(Impl& impl, const GlPipelineEntry& pipeline) noexcept;
void ApplyCullState(Impl& impl, const GlPipelineEntry& pipeline) noexcept;
void ApplyScissorState(Impl& impl, bool enabled, rhi::i32 x, rhi::i32 y, rhi::i32 width,
                       rhi::i32 height) noexcept;
void ApplyViewportState(Impl& impl, rhi::i32 x, rhi::i32 y, rhi::i32 width, rhi::i32 height,
                        float minDepth, float maxDepth) noexcept;
void SetColorMaskDirect(Impl& impl, rhi::u8 mask) noexcept;
void SetDepthMaskDirect(Impl& impl, bool writeEnabled) noexcept;
[[nodiscard]] bool ReflectProgram(Impl& impl, GlPipelineEntry& pipeline, rhi::u32 program) noexcept;
[[nodiscard]] bool CompileGlShader(rhi::u32& outShader, StringView source, rhi::ShaderStage stage,
                                   Impl& impl) noexcept;
[[nodiscard]] bool LinkGlProgram(rhi::u32& outProgram, rhi::u32 vertexShader, rhi::u32 fragmentShader,
                                 Impl& impl, StringView vertexSource, StringView fragmentSource) noexcept;
#endif

} // namespace nova::rhi::webgl2
