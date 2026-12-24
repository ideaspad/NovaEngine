#pragma once

#include "webgl2_device.hpp"
#include "device/backend_index.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "sequence/array.hpp"
#include "text/string.hpp"

namespace nova::rhi::webgl2::detail {

inline constexpr rhi::u32 kGlContextLostWebgl = 0x9242u;
inline constexpr rhi::u32 kGlContextLostKhr = 0x0507u;
inline constexpr size_t kMaxWebGL2InFlightSyncs = 256u;
inline constexpr rhi::u32 kMaxCachedVaos = 32u;
inline constexpr rhi::u32 kMaxVaoAttribs = 16u;
inline constexpr rhi::u32 kMaxCachedUboBindings = 16u;
inline constexpr rhi::u32 kMaxCachedTextureUnits = 32u;
inline constexpr rhi::u32 kMaxPipelineSamplers = 16u;
inline constexpr rhi::u32 kMaxPipelineBlocks = 16u;

struct GlBufferEntry {
    rhi::u64 handleRaw = 0;
    rhi::u64 backendId = 0;
    rhi::u32 glBuffer = 0;
    rhi::u64 size = 0;
    bool isIndexBuffer = false;
};

struct GlTextureEntry {
    rhi::u64 handleRaw = 0;
    rhi::u64 backendId = 0;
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
    rhi::u32 glBaseLevel = 0;
    rhi::u32 glMaxLevel = 0;
    rhi::u32 bytesPerPixel = 0;
    rhi::Format rhiFormat = rhi::Format::Undefined;
    bool isDepth = false;
    bool isStencil = false;
    bool colorRenderable = false;
    bool isDefaultFramebuffer = false;
    bool storedTopRowFirst = true;
};

struct GlSamplerEntry {
    rhi::u64 handleRaw = 0;
    rhi::u64 backendId = 0;
    rhi::u32 glSampler = 0;
};

struct GlShaderEntry {
    rhi::u64 handleRaw = 0;
    rhi::u64 backendId = 0;
    rhi::u32 glShader = 0;
    rhi::ShaderStage stage = rhi::ShaderStage::None;
};

struct GlSamplerUniform {
    char name[128] = {};
    rhi::i32 location = -1;
    rhi::u32 textureUnit = 0;
};

struct GlUniformBlock {
    char name[128] = {};
    rhi::u32 index = 0;
    rhi::u32 glBindingPoint = 0;
    rhi::u32 dataSize = 0;
};

struct GlBindingPlan {
    struct UboSlot {
        rhi::u32 group = 0;
        rhi::u32 binding = 0;
        rhi::u32 blockPoint = 0;
        rhi::u32 minByteSize = 0;
    };
    struct CombinedSamplerSlot {
        rhi::u32 imageGroup = 0;
        rhi::u32 imageBinding = 0;
        rhi::u32 samplerGroup = 0;
        rhi::u32 samplerBinding = 0;
        rhi::u32 unit = 0;
        bool hasSampler = false;
    };

    rhi::u32 groupCount = 0;
    rhi::BindGroupLayoutHandle groupLayouts[4]{};
    UboSlot ubos[kMaxPipelineBlocks]{};
    rhi::u32 uboCount = 0;
    CombinedSamplerSlot samplers[kMaxPipelineSamplers]{};
    rhi::u32 samplerCount = 0;
};

struct GlProgramEntry {
    rhi::u64 programId = 0;
    rhi::u64 vsHandleRaw = 0;
    rhi::u64 fsHandleRaw = 0;
    rhi::u64 layoutHash = 0;
    rhi::u32 glProgram = 0;
    rhi::u32 refCount = 0;
    bool hasProgramDesc = false;
    rhi::PipelineOutputOrientation outputOrientation = rhi::PipelineOutputOrientation::Direct;
    rhi::Digest256 mappingDigest{};
    rhi::u64 programDescHash = 0;
    rhi::u32 samplerUniformCount = 0;
    GlSamplerUniform samplerUniforms[kMaxPipelineSamplers]{};
    rhi::u32 blockCount = 0;
    GlUniformBlock blocks[kMaxPipelineBlocks]{};
    rhi::u32 integerAttribMask = 0;
    GlBindingPlan bindingPlan{};
};

struct GlPipelineEntry {
    rhi::u64 handleRaw = 0;
    rhi::u64 backendId = 0;
    rhi::u64 programId = 0;
    rhi::u32 glProgram = 0;
    rhi::u32 topology = 0;
    rhi::u8 cullMode = 0;
    rhi::u8 frontFace = 0;
    rhi::u8 writeMask = 0x0F;
    rhi::BlendState blend{};
    rhi::DepthStencilState depthStencil{};
    bool hasProgramDesc = false;
    rhi::PipelineOutputOrientation outputOrientation = rhi::PipelineOutputOrientation::Direct;
};

struct GlFboAttachmentKey {
    rhi::u64 colorViews[4] = {0, 0, 0, 0};
    rhi::u64 colorTextures[4] = {0, 0, 0, 0};
    rhi::u32 colorCount = 0;
    rhi::u64 depthView = 0;
    rhi::u64 depthTexture = 0;

    [[nodiscard]] bool operator==(const GlFboAttachmentKey& other) const noexcept {
        if (colorCount != other.colorCount || depthView != other.depthView || depthTexture != other.depthTexture) {
            return false;
        }
        for (rhi::u32 i = 0; i < colorCount; ++i) {
            if (colorViews[i] != other.colorViews[i] || colorTextures[i] != other.colorTextures[i]) {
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
    rhi::u32 slot = 0;
};

struct GlVaoAttribKey {
    rhi::u32 location = 0;
    rhi::u32 glBuffer = 0;
    rhi::u64 bufferHandleRaw = 0;
    rhi::u32 stride = 0;
    rhi::u32 segmentBaseOffset = 0;
    rhi::u32 relativeOffset = 0;
    rhi::VertexFormat format = rhi::VertexFormat::Float32;
    rhi::u8 divisor = 0;
    rhi::u8 isInteger = 0;
    rhi::u8 normalized = 0;

    [[nodiscard]] bool operator==(const GlVaoAttribKey& o) const noexcept {
        return location == o.location && glBuffer == o.glBuffer && bufferHandleRaw == o.bufferHandleRaw &&
               stride == o.stride && segmentBaseOffset == o.segmentBaseOffset && relativeOffset == o.relativeOffset &&
               format == o.format && divisor == o.divisor && isInteger == o.isInteger && normalized == o.normalized;
    }
};

struct GlVaoKey {
    rhi::u32 contextGeneration = 0;
    rhi::u32 attribCount = 0;
    rhi::u32 indexGlBuffer = 0;
    rhi::u64 indexHandleRaw = 0;
    GlVaoAttribKey attribs[kMaxVaoAttribs]{};

    [[nodiscard]] bool operator==(const GlVaoKey& o) const noexcept {
        if (contextGeneration != o.contextGeneration || attribCount != o.attribCount ||
            indexGlBuffer != o.indexGlBuffer || indexHandleRaw != o.indexHandleRaw) {
            return false;
        }
        for (rhi::u32 i = 0; i < attribCount; ++i) {
            if (!(attribs[i] == o.attribs[i])) {
                return false;
            }
        }
        return true;
    }
};

struct GlVaoCacheSlot {
    bool valid = false;
    rhi::u32 glVao = 0;
    rhi::u32 enabledAttribMask = 0;
    rhi::u64 lastUsedStamp = 0;
    GlVaoKey key{};
};

struct GlUboCacheSlot {
    bool known = false;
    rhi::u32 glBuffer = 0;
    rhi::u64 bufferHandleRaw = 0;
    rhi::u32 offset = 0;
    rhi::u32 size = 0;
};

struct GlTextureUnitCacheSlot {
    bool knownTexture = false;
    rhi::u32 glTarget = 0;
    rhi::u32 glTexture = 0;
    rhi::u64 textureHandleRaw = 0;
    bool knownSampler = false;
    rhi::u32 glSampler = 0;
    rhi::u64 samplerHandleRaw = 0;
};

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

    bool knownStencil = false;
    bool stencilEnabled = false;
    rhi::u32 stencilFrontFunc = 0;
    rhi::u32 stencilBackFunc = 0;
    rhi::u32 stencilRef = 0;
    rhi::u32 stencilReadMask = 0xFFu;
    rhi::u32 stencilWriteMask = 0xFFu;
    rhi::u32 stencilFrontFail = 0;
    rhi::u32 stencilFrontDepthFail = 0;
    rhi::u32 stencilFrontPass = 0;
    rhi::u32 stencilBackFail = 0;
    rhi::u32 stencilBackDepthFail = 0;
    rhi::u32 stencilBackPass = 0;
    bool knownStencilMask = false;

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

    bool knownActiveTexture = false;
    rhi::u32 activeTextureUnit = 0;

    GlUboCacheSlot uboBindings[kMaxCachedUboBindings]{};
    GlTextureUnitCacheSlot textureUnits[kMaxCachedTextureUnits]{};
    WebGL2StateCacheStats stats{};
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
    bool isDefaultFramebuffer = false;
};

struct DrawState {
    bool inPass = false;
    bool isDefaultFramebuffer = false;
    rhi::u32 fbo = 0;
    rhi::u32 targetWidth = 0;
    rhi::u32 targetHeight = 0;
    rhi::u32 colorCount = 0;
    rhi::TextureHandle colorTextures[4]{};
    rhi::u32 colorBaseMips[4] = {};
    rhi::Format colorFormats[4] = {};
    rhi::TextureHandle depthTexture{};
    rhi::u32 depthBaseMip = 0;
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
};

template <typename T>
[[nodiscard]] inline bool PushBack(rhi::detail::PodVec<T>& array, const T& value) noexcept {
    if (array.Size() >= array.Capacity()) {
        if (array.Capacity() > (SIZE_MAX / 2u)) {
            return false;
        }
        const size_t next = array.Capacity() == 0 ? 64u : array.Capacity() * 2u;
        if (!array.Reserve(next)) {
            return false;
        }
    }
    return array.TryPushBack(value);
}

template <typename T>
inline void EraseAt(rhi::detail::PodVec<T>& array, size_t index) noexcept {
    if (index >= array.Size()) {
        return;
    }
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
    bool forceRebind = false;
    bool defaultHasDepth = true;
    bool defaultHasStencil = false;
    rhi::u32 lastUnpackAlignment = 4;
    rhi::u32 lastGlError = 0;
    rhi::u32 scratchVao = 0;
    rhi::u32 unpackRowBuffer = 0;
    rhi::u32 unpackRowCapacity = 0;
    rhi::u32 boundVao = 0;
    rhi::u32 scratchEnabledAttribMask = 0;
    rhi::u32 tempFbo = 0;
    rhi::u32 boundFbo = 0;
    rhi::u64 nextProgramId = 0;
    rhi::u64 vaoStampCounter = 0;

    // Virtual default framebuffer 0 target handles (lazily acquired).
    WebGL2DefaultFramebuffer defaultFramebuffer{};
    bool hasDefaultFramebuffer = false;

    rhi::BackendObjectTable<rhi::BufferTag, GlBufferEntry> buffers;
    rhi::BackendObjectTable<rhi::TextureTag, GlTextureEntry> textures;
    rhi::BackendObjectTable<rhi::SamplerTag, GlSamplerEntry> samplers;
    rhi::BackendObjectTable<rhi::ShaderModuleTag, GlShaderEntry> shaders;
    rhi::BackendObjectTable<rhi::RenderPipelineTag, GlPipelineEntry> pipelines;
    rhi::detail::PodVec<GlProgramEntry> programs;
    rhi::detail::PodVec<GlFboEntry> fbos;
    rhi::detail::PodVec<GlInFlightSync> inFlightSyncs;
    GlVaoCacheSlot vaoCache[kMaxCachedVaos]{};
    GlStateCache state{};
    WebGL2ProgramStats programStats{};
    WebGL2SyncStats syncStats{};
    bool syncFaulted = false;
    rhi::u32 forcedFenceTimeoutPolls = 0;
    bool failNextFenceWait = false;
    bool failNextFenceCreate = false;
    bool failNextRestore = false;

    explicit Impl(AllocatorContext a) noexcept
        : allocator(a), lastDiagnostic(a), programs(a), fbos(a), inFlightSyncs(a) {}

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
};

[[nodiscard]] inline GlProgramEntry* FindProgramById(Impl& impl, rhi::u64 programId) noexcept {
    for (size_t i = 0; i < impl.programs.Size(); ++i) {
        GlProgramEntry* item = impl.programs.TryGet(i);
        if (item != nullptr && item->programId == programId) {
            return item;
        }
    }
    return nullptr;
}

[[nodiscard]] inline const GlProgramEntry* FindProgramById(const Impl& impl, rhi::u64 programId) noexcept {
    for (size_t i = 0; i < impl.programs.Size(); ++i) {
        const GlProgramEntry* item = impl.programs.TryGet(i);
        if (item != nullptr && item->programId == programId) {
            return item;
        }
    }
    return nullptr;
}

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
    bool coreLinearFilterable = false;
};

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_WEBGL2_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_WEBGL2_NOINLINE __declspec(noinline)
#else
#define NOVA_WEBGL2_NOINLINE
#endif

[[nodiscard]] bool MapGlFormat(rhi::Format format, GlFormatMapping& out) noexcept;
// Values shared with NovaGlSync in webgl2_device.cpp. Slot zero denotes failure.
enum class SyncOp : rhi::u32 { Create = 0, Poll = 1, Delete = 2, ForgetContext = 3 };
[[nodiscard]] rhi::u32 AccessSync(const Impl& impl, SyncOp op, rhi::u32 slot = 0) noexcept;
[[nodiscard]] rhi::u32 DrainGlError() noexcept;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] NOVA_WEBGL2_NOINLINE Error MakeGlErrorShipping(ErrorCode code,
                                                             rhi::u32 position = 0) noexcept;
#define NOVA_GL_ERROR(code, msg, pos) MakeGlErrorShipping((code), (pos))
#define NOVA_GL_DIAG_ERROR(impl, code, pos) MakeGlErrorShipping((code), (pos))
#define NOVA_GL_FAIL(impl, code, msg, pos) Result<void>::Failure(MakeGlErrorShipping((code), (pos)))
#define NOVA_GL_SET_DIAG(impl, text) ((void)0)
#define NOVA_GL_SET_DIAG_ERR(impl, what, glErr) ((void)0)
#define NOVA_GL_SET_DIAG_COMPILE(impl, src, log, isLink, glErr) ((void)0)
#else
[[nodiscard]] NOVA_WEBGL2_NOINLINE Error MakeGlErrorDev(ErrorCode code, StringView message,
                                                        rhi::u32 position = 0) noexcept;
[[nodiscard]] NOVA_WEBGL2_NOINLINE Error MakeGlFailDev(Impl& impl, ErrorCode code, const char* message,
                                                       rhi::u32 position = 0) noexcept;
void SetDiag(Impl& impl, const char* text) noexcept;
void SetDiagGlError(Impl& impl, const char* what, rhi::u32 glError) noexcept;
void SetDiagCompileFailure(Impl& impl, StringView source, const char* infoLog, bool linkFailure,
                           rhi::u32 glError) noexcept;
#define NOVA_GL_ERROR(code, msg, pos) MakeGlErrorDev((code), StringView(msg), (pos))
#define NOVA_GL_DIAG_ERROR(impl, code, pos) MakeGlErrorDev((code), (impl).lastDiagnostic.View(), (pos))
#define NOVA_GL_FAIL(impl, code, msg, pos) Result<void>::Failure(MakeGlFailDev((impl), (code), (msg), (pos)))
#define NOVA_GL_SET_DIAG(impl, text) SetDiag((impl), (text))
#define NOVA_GL_SET_DIAG_ERR(impl, what, glErr) SetDiagGlError((impl), (what), (glErr))
#define NOVA_GL_SET_DIAG_COMPILE(impl, src, log, isLink, glErr) \
    SetDiagCompileFailure((impl), (src), (log), (isLink), (glErr))
#endif
[[nodiscard]] bool InitializeGlRuntime(WebGL2Device& device, Impl& impl) noexcept;
void DestroyGlObjectsAndRuntime(Impl& impl) noexcept;
void ClearGlMapsWithoutDelete(Impl& impl) noexcept;
void ResetStateCache(Impl& impl, bool countInvalidation) noexcept;
void InvalidateTextureUnitCache(Impl& impl, rhi::u32 unit) noexcept;
void InvalidateBufferFromCaches(Impl& impl, rhi::u64 handleRaw, rhi::u32 glBuffer) noexcept;
void InvalidateTextureFromCaches(Impl& impl, rhi::u64 handleRaw, rhi::u32 glTexture) noexcept;
void InvalidateSamplerFromCaches(Impl& impl, rhi::u64 handleRaw, rhi::u32 glSampler) noexcept;
void ApplyProgram(Impl& impl, rhi::u32 program) noexcept;
void ApplyBlendState(Impl& impl, const rhi::BlendState& blend, rhi::u8 writeMask) noexcept;
void ApplyDepthState(Impl& impl, const rhi::DepthStencilState& ds) noexcept;
void ApplyStencilState(Impl& impl, const rhi::DepthStencilState& ds) noexcept;
void ApplyCullState(Impl& impl, const GlPipelineEntry& pipeline, bool invertFrontFace) noexcept;
void ApplyScissorState(Impl& impl, bool enabled, rhi::i32 x, rhi::i32 y, rhi::i32 width,
                       rhi::i32 height) noexcept;
void ApplyViewportState(Impl& impl, rhi::i32 x, rhi::i32 y, rhi::i32 width, rhi::i32 height,
                        float minDepth, float maxDepth) noexcept;
void ApplyUboBinding(Impl& impl, rhi::u32 blockPoint, rhi::u32 glBuffer, rhi::u64 handleRaw,
                     rhi::u32 offset, rhi::u32 size) noexcept;
void ApplyTextureUnitBinding(Impl& impl, rhi::u32 unit, rhi::u32 glTarget, rhi::u32 glTexture,
                             rhi::u64 texHandleRaw, rhi::u32 glSampler, rhi::u64 samplerHandleRaw) noexcept;
void SetColorMaskDirect(Impl& impl, rhi::u8 mask) noexcept;
void SetDepthMaskDirect(Impl& impl, bool writeEnabled) noexcept;
void SetStencilMaskDirect(Impl& impl, rhi::u32 writeMask) noexcept;
[[nodiscard]] bool ReflectProgram(Impl& impl, GlProgramEntry& programEntry, rhi::u32 program) noexcept;
[[nodiscard]] bool CompileGlShader(rhi::u32& outShader, StringView source, rhi::ShaderStage stage,
                                   Impl& impl) noexcept;
[[nodiscard]] bool LinkGlProgram(rhi::u32& outProgram, rhi::u32 vertexShader, rhi::u32 fragmentShader,
                                 Impl& impl, StringView vertexSource, StringView fragmentSource) noexcept;
#endif

} // namespace nova::rhi::webgl2
