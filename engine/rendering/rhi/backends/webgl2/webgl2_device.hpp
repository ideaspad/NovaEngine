#pragma once

#include "device/device.hpp"
#include "device/device_base.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::rhi::webgl2 {

namespace detail {
struct Impl;
}

struct WebGL2DeviceDesc {
    StringView canvasSelector = StringView("#nova-webgl2-fixture");
    rhi::u32 width = 65;
    rhi::u32 height = 37;
    bool antialias = false;
    bool alpha = false;
    bool depth = true;
    bool stencil = false;
    bool preserveDrawingBuffer = true;
    bool highPerformance = false;
    bool failIfMajorPerformanceCaveat = false;
    size_t uploadRingBytes = 256u * 1024u;
    bool enableValidation = false;
};

// Raw limits are probed from the live context (never assumed); DeviceCaps is
// populated from these values during creation.
struct WebGL2ContextInfo {
    bool isWebGL2 = false;
    bool contextLost = false;
    rhi::u32 contextGeneration = 0;
    rhi::u32 drawingBufferWidth = 0;
    rhi::u32 drawingBufferHeight = 0;

    rhi::i32 maxTextureSize = 0;
    rhi::i32 maxCubeMapTextureSize = 0;
    rhi::i32 max3DTextureSize = 0;
    rhi::i32 maxArrayTextureLayers = 0;
    rhi::i32 maxTextureImageUnits = 0;
    rhi::i32 maxVertexTextureImageUnits = 0;
    rhi::i32 maxCombinedTextureImageUnits = 0;
    rhi::i32 maxColorAttachments = 0;
    rhi::i32 maxDrawBuffers = 0;
    rhi::i32 maxVertexAttribs = 0;
    rhi::i32 maxUniformBlockSize = 0;
    rhi::i32 maxUniformBufferBindings = 0;
    rhi::i32 uniformBufferOffsetAlignment = 0;
    rhi::i32 maxRenderbufferSize = 0;
    rhi::i32 maxSamples = 0;
    rhi::i32 maxVaryingVectors = 0;
    rhi::i32 maxVertexUniformVectors = 0;
    rhi::i32 maxFragmentUniformVectors = 0;
    rhi::u64 maxElementIndex = 0;
    rhi::i32 maxElementIndices = 0;
    rhi::i32 maxElementVertices = 0;

    char vendor[128] = {};
    char renderer[256] = {};
    char version[128] = {};
    char shadingLanguageVersion[128] = {};
    bool hasFloatLinear = false;
    bool hasParallelShaderCompile = false;
};

struct WebGL2UniformFieldDesc {
    StringView name;
    rhi::u32 offset = 0;
    rhi::u32 size = 0;
};

struct WebGL2UniformBlockField {
    char name[64] = {};
    rhi::u32 offset = 0;
    rhi::u32 size = 0;
    rhi::u32 arrayStride = 0;
    rhi::u32 matrixStride = 0;
    rhi::u32 type = 0;
    bool rowMajor = false;
};

struct WebGL2UniformBlockReport {
    rhi::u32 blockIndex = 0;
    rhi::u32 blockBinding = 0;
    rhi::u32 dataSize = 0;
    rhi::u32 fieldCount = 0;
    WebGL2UniformBlockField fields[16] = {};
};

struct WebGL2FramebufferDesc {
    rhi::TextureViewHandle colorViews[4] = {};
    rhi::u32 colorCount = 0;
    rhi::TextureViewHandle depthView = {};
};

struct WebGL2DefaultFramebuffer {
    rhi::TextureHandle colorTexture{};
    rhi::TextureViewHandle colorView{};
    rhi::TextureHandle depthTexture{};
    rhi::TextureViewHandle depthView{};
    rhi::u32 width = 0;
    rhi::u32 height = 0;
    bool hasDepth = false;
    bool hasStencil = false;
};

struct WebGL2TextureUpload {
    rhi::TextureHandle texture = {};
    rhi::u32 mipLevel = 0;
    rhi::u32 arrayLayer = 0;
    rhi::u32 originX = 0;
    rhi::u32 originY = 0;
    rhi::u32 originZ = 0;
    rhi::u32 width = 0;
    rhi::u32 height = 0;
    rhi::u32 depth = 1;
    rhi::u32 bytesPerRow = 0;
    rhi::u32 rowsPerImage = 0;
};

struct WebGL2StateCacheStats {
    rhi::u64 blendApplies = 0;
    rhi::u64 blendSkips = 0;
    rhi::u64 depthApplies = 0;
    rhi::u64 depthSkips = 0;
    rhi::u64 cullApplies = 0;
    rhi::u64 cullSkips = 0;
    rhi::u64 scissorApplies = 0;
    rhi::u64 scissorSkips = 0;
    rhi::u64 programApplies = 0;
    rhi::u64 programSkips = 0;
    rhi::u64 viewportApplies = 0;
    rhi::u64 viewportSkips = 0;
    rhi::u64 invalidations = 0;
    rhi::u64 stencilApplies = 0;
    rhi::u64 stencilSkips = 0;
    rhi::u64 vaoApplies = 0;
    rhi::u64 vaoSkips = 0;
    rhi::u64 uboApplies = 0;
    rhi::u64 uboSkips = 0;
    rhi::u64 textureApplies = 0;
    rhi::u64 textureSkips = 0;
    rhi::u64 linkTimeUniformBindings = 0;
    rhi::u64 drawTimeUniformBindings = 0;
};

struct WebGL2ProgramStats {
    rhi::u64 programsLinked = 0;
    rhi::u64 programCacheHits = 0;
    rhi::u64 livePrograms = 0;
    rhi::u64 programsDeleted = 0;
};

struct WebGL2SyncStats {
    rhi::u64 nativeDrawCalls = 0;
    rhi::u64 nativeClearCalls = 0;
    rhi::u64 nativeCopyCalls = 0;
    rhi::u64 fencesCreated = 0;
    rhi::u64 fencesSignaled = 0;
    rhi::u64 fencesDeleted = 0;
    rhi::u64 fenceTimeouts = 0;
    rhi::u64 fenceWaitFailures = 0;
    rhi::u64 inFlightBatches = 0;
    bool syncFaulted = false;
    rhi::u64 pboTextureUploads = 0;
    rhi::u64 cpuTextureUploads = 0;
    rhi::u64 bufferReadbacks = 0;
    rhi::u64 inStreamBarriersConsumed = 0;
    rhi::u64 defaultFramebufferPasses = 0;
};

// WebGL2 backend (Tier 0): derives from DeviceBase for generational handles,
// resource validation and submission tokens, while creating and translating
// real WebGL2 objects in Emscripten/Chrome. On native hosts Create() returns a
// clean UnsupportedPlatform error and the header remains SDK/STL-free.
class WebGL2Device final : public DeviceBase {
public:
    ~WebGL2Device() override;
    WebGL2Device(const WebGL2Device&) = delete;
    WebGL2Device& operator=(const WebGL2Device&) = delete;

    [[nodiscard]] static bool IsPlatformSupported() noexcept;
    [[nodiscard]] static Result<Unique<WebGL2Device>> Create(
            AllocatorContext allocator, const WebGL2DeviceDesc& desc = WebGL2DeviceDesc{},
            String* outDiagnostic = nullptr) noexcept;

    [[nodiscard]] const WebGL2ContextInfo& GetContextInfo() const noexcept;
    [[nodiscard]] bool IsContextLost() const noexcept;
    [[nodiscard]] StringView LastDiagnostic() const noexcept;
    [[nodiscard]] rhi::u32 PollGlError() noexcept;
    [[nodiscard]] rhi::u32 LastUnpackAlignment() const noexcept;
    [[nodiscard]] WebGL2StateCacheStats GetStateCacheStats() const noexcept;
    [[nodiscard]] WebGL2ProgramStats GetProgramStats() const noexcept;
    [[nodiscard]] WebGL2SyncStats GetSyncStats() const noexcept;
    void InvalidateStateCache() noexcept;
    void SetForceRebind(bool enabled) noexcept;
    [[nodiscard]] bool ForceRebindEnabled() const noexcept;

#if NOVA_RHI_ENABLE_TEST_HOOKS
    void SimulateExternalGlStateMutationForTest() noexcept;
    void SimulateNextFenceTimeoutsForTest(rhi::u32 timeoutPolls) noexcept;
    void SimulateNextFenceWaitFailureForTest() noexcept;
    void SimulateNextFenceCreateFailureForTest() noexcept;
    void SimulateNextRestoreFailureForTest() noexcept;
    [[nodiscard]] Result<void> TriggerContextLossForTest() noexcept;
    [[nodiscard]] Result<void> FinishContextRestoreForTest() noexcept;
#endif

    [[nodiscard]] Result<WebGL2DefaultFramebuffer> AcquireDefaultFramebuffer() noexcept;
    [[nodiscard]] Result<void> ReleaseDefaultFramebuffer() noexcept;
    [[nodiscard]] bool IsDefaultFramebufferView(rhi::TextureViewHandle view) const noexcept;
    [[nodiscard]] Result<void> GenerateMipmaps(rhi::TextureHandle texture) noexcept;

    [[nodiscard]] Result<void> ReadBufferRange(BufferHandle buffer, rhi::u64 offset, rhi::u64 size,
                                               Span<rhi::u8> out) noexcept;
    [[nodiscard]] Result<void> WriteTexturePixels(const WebGL2TextureUpload& upload,
                                                  Span<const rhi::u8> data) noexcept;
    [[nodiscard]] Result<void> ReadTextureRGBA8TopLeft(TextureHandle texture, rhi::u32 mipLevel,
                                                       Span<rhi::u8> outRGBA8) noexcept;
    [[nodiscard]] Result<void> ClearDefaultFramebuffer(const ColorF& color, float depth = 1.0f) noexcept;
    [[nodiscard]] Result<void> ReadDefaultFramebufferRGBA8TopLeft(Span<rhi::u8> outRGBA8) noexcept;
    [[nodiscard]] Result<void> ValidateFramebufferAttachments(const WebGL2FramebufferDesc& desc) const noexcept;
    [[nodiscard]] Result<WebGL2UniformBlockReport> ReflectUniformBlock(RenderPipelineHandle pipeline,
                                                                       StringView blockName) const noexcept;
    [[nodiscard]] Result<void> ValidateUniformBlockLayout(RenderPipelineHandle pipeline, StringView blockName,
                                                          Span<const WebGL2UniformFieldDesc> fields,
                                                          rhi::u32 hostStructSize,
                                                          rhi::u32 bufferBindingOffset) const noexcept;
    [[nodiscard]] Result<void> RecompilePipeline(RenderPipelineHandle pipeline, StringView vertexSource,
                                                 StringView fragmentSource) noexcept;

    [[nodiscard]] Result<BufferHandle> CreateBuffer(const BufferDesc& desc) override;
    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override;
    [[nodiscard]] Result<SamplerHandle> CreateSampler(const SamplerDesc& desc) override;
    [[nodiscard]] Result<ShaderModuleHandle> CreateShaderModule(const ShaderModuleDesc& desc) override;
    [[nodiscard]] Result<RenderPipelineHandle> CreateRenderPipeline(const RenderPipelineDesc& desc) override;
    [[nodiscard]] Result<SwapchainHandle> CreateSwapchain(const SwapchainDesc& desc) override;
    [[nodiscard]] Result<void> WriteBuffer(BufferHandle buffer, rhi::u64 offset, Span<const rhi::u8> data) override;
    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) override;
    [[nodiscard]] Result<void> WaitIdle() override;
    void Poll() noexcept override;
    [[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format) const noexcept override;

private:
    WebGL2Device(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc,
                 const WebGL2ContextInfo& contextInfo, int contextHandle, bool defaultDepth,
                 bool defaultStencil) noexcept;
    [[nodiscard]] Result<void> ValidateCommandBuffer(const CommandBuffer& commandBuffer) const noexcept;
    [[nodiscard]] Result<void> ExecuteCommandBuffer(const CommandBuffer& commandBuffer,
                                                    bool& outIssuedNativeCommands,
                                                    rhi::u32& outExecutedCommands) noexcept;
    void RetireDrainedInFlightSyncs() noexcept;

    detail::Impl* m_impl = nullptr;
    mutable WebGL2ContextInfo m_contextInfo{};
    int m_contextHandle = 0;

protected:
#if defined(__EMSCRIPTEN__)
    void OnDeviceLostMarked(ErrorCode reason) noexcept override;
#endif
    [[nodiscard]] Result<void> OnBackendPreflightFrame(const FramePreflightRequest& request) const noexcept override;
    void OnBackendRetire(ResourceKind kind, rhi::u64 handleRaw, rhi::u64 backendId,
                         SubmissionToken retireAfter) noexcept override;
    void OnBackendDestroy(ResourceKind kind, rhi::u64 handleRaw, rhi::u64 backendId) noexcept override;
};

} // namespace nova::rhi::webgl2
