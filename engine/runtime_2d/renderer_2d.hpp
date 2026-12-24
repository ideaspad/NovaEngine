#pragma once

#include <stdint.h>

#include "batcher2d.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "runtime2d_types.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::runtime2d {

namespace detail {

// Only these two specific GPU waits defer presentation. A full batch, missing
// binding or an oversized glyph is a regular capacity error.
inline constexpr char kFrameSlotBackpressureSource[] = "Renderer2D.BatchFrames2D.BeginFrame";

[[nodiscard]] inline bool IsFrameSlotBackpressure(const Error& error) noexcept {
    return error.code == ErrorCode::OutOfCapacity && error.sourceTag == StringView(kFrameSlotBackpressureSource);
}

[[nodiscard]] inline bool IsGlyphFencePending(const Error& error) noexcept {
    return error.code == ErrorCode::OutOfCapacity && error.sourceTag == StringView("UI.GlyphAtlas.InFlight");
}

[[nodiscard]] inline bool IsPresentationBackpressure(const Error& error) noexcept {
    return IsFrameSlotBackpressure(error) || IsGlyphFencePending(error);
}

} // namespace detail

struct Renderer2DConfig {
    AllocatorContext allocator{};
    rhi::IDevice* device = nullptr;
    IReadbackProvider* readbackProvider = nullptr;
    uint32_t width = kDefaultViewportWidth;
    uint32_t height = kDefaultViewportHeight;
    rhi::Format colorFormat = rhi::Format::RGBA8Unorm;
    bool createOffscreenTarget = true;
    uint32_t maxTextureSlots = 4u;
    StringView buildId{};
    uint64_t sessionId = 1u;
    void* clockContext = nullptr;
    uint64_t (*clockNowNs)(void* ctx) noexcept = nullptr;
    // Borrowed for Initialize only. Formal packages require both, rebuilt together on device recovery.
    Span<const uint8_t> shaderManifestV2{};
    Span<const uint8_t> builtinNvsh{};
    bool enableModalBackdropBlur = false;
};

// TD-020: Path A/B/C & TD-030 dynamic offscreen render target telemetry.
struct FramePathTelemetry {
    uint32_t logicalPassCount = 0u;
    uint32_t physicalPassCount = 0u;
    uint32_t mergedPassCount = 0u;
    uint32_t culledPassCount = 0u;
    uint32_t blurPassesExecuted = 0u;
    uint32_t blurPassesCulled = 0u;
    bool modalBackdropBlurEnabled = false;
    bool modalBackdropBlurActive = false;
    bool passMergingEnabled = true;
    bool worldCaptureExecuted = false;
    bool fullFrameCaptureExecuted = false;
    uint64_t blurResidentBytes = 0u;
    uint64_t blurPeakBytes = 0u;
    uint32_t offscreenTargetsRendered = 0u;
    uint32_t offscreenPassCount = 0u;
    uint32_t offscreenSubmitCount = 0u;
    uint64_t offscreenCpuRenderNs = 0u;
};

// TD-030: Per-offscreen-target dynamic camera descriptor.
struct OffscreenCameraConfig {
    Vec2 position{0.0f, 0.0f};
    float zoom = 1.0f;
    float rotationRad = 0.0f;
    rhi::ColorF clearColor{0.08f, 0.12f, 0.20f, 1.0f};
    Rect2 viewportRect{};
    bool hasViewportRect = false;
    uint32_t kindMask = 0u; // 0 => include all active SceneWorld entity kinds
    bool renderLivePresentation = true;
};

// TD-030: Per-target render / error status (localized to individual logical target slot).
struct OffscreenTargetRenderStatus {
    uint32_t targetSlot = 0u;
    bool active = false;
    bool hasCamera = false;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint64_t contentVersion = 0u;
    uint64_t cameraGeneration = 0u;
    uint64_t extractedSceneHash = 0u;
    uint32_t extractedDrawCount = 0u;
    uint32_t renderCount = 0u;
    uint32_t failureCount = 0u;
    bool clampedEmptyViewport = false;
    rhi::SubmissionToken lastSubmissionToken{};
    Error lastError{};
};

// TD-030: Explicit per-target recovery report on RebindDevice (never masks partial failure).
struct OffscreenRecoveryReport {
    uint32_t totalActiveTargets = 0u;
    uint32_t recoveredTargetCount = 0u;
    uint32_t failedTargetCount = 0u;
    uint32_t firstFailedTargetSlot = 0u;
    uint32_t firstFailedTargetOrdinal = UINT32_MAX;
    bool allRecovered = true;
    Error firstError{};
};

// TD-030: Result of hit-testing / clicking a <nova-view> slot via last committed frame snapshot.
struct OffscreenSlotHitInfo {
    bool hit = false;
    ErrorCode rejectReason = ErrorCode::Ok;
    uint32_t documentSlot = 0u;
    uint32_t slotIndex = 0u;
    uint32_t targetSlot = 0u;
    uint64_t presentationToken = 0u;
    Vec2 sourcePoint{};
    Vec2 uvPoint{};
    Vec2 targetPixelPoint{};
    Vec2 worldPoint{};
    bool hasWorldPoint = false;
};

struct Renderer2DImpl;

// Production 2D renderer submitting Graphics2D streams directly through Batcher2D::SubmitToDevice (P0-4).
// - Uses triple-buffered GPU ring slots so normal presentation performs ZERO WaitIdle() calls.
// - Separates normal rendering from explicit on-demand screenshot readback via RequestReadback().
// - Public header strictly hides Vulkan, WebGL2, shader blobs, RmlUi, and STL (ADR-0012).
class Renderer2D {
public:
    static constexpr rhi::ColorF kMainClearColor{0.05f, 0.08f, 0.14f, 1.0f};
    static constexpr uint32_t kFrameSlots = 3u;

    Renderer2D() noexcept = default;
    ~Renderer2D() { Shutdown(); }
    Renderer2D(const Renderer2D&) = delete;
    Renderer2D& operator=(const Renderer2D&) = delete;

    [[nodiscard]] Result<void> Initialize(const Renderer2DConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    // GPU device loss / context recovery lifecycle (REC-13 / WIRE-04):
    // - OnDeviceLost() detaches from the lost device and rejects all subsequent GPU submissions.
    // - RebindDevice() rebuilds GPU pipelines/buffers/textures (including cached external sprites) on the new device
    //   and resets ResourceStateTracker so zero stale handle entries cross device generations.
    void OnDeviceLost() noexcept;
    // Cross-frame external texture view cache invalidation & GPU-fence-safe retirement (G13 / RFC-0012):
    // - Regular frames keep external views cached across frames (0 per-frame destroy/recreate, 0 slot gen burn).
    // - Call InvalidateExternalTextureView / InvalidateAllExternalTextureViews on UI close / font / locale change.
    [[nodiscard]] Result<void> MarkExternalColorTarget(rhi::TextureHandle texture) noexcept;
    // The live effect consumes the complete sampled target at its requested square extent.
    [[nodiscard]] Result<void> MarkLiveVfxColorTarget(rhi::TextureHandle texture, uint32_t sampledSide) noexcept;
    void InvalidateExternalTextureView(rhi::TextureHandle texture) noexcept;
    void InvalidateAllExternalTextureViews() noexcept;
    void ReclaimRetiredExternalViews() noexcept;
    void ReleaseExternalTextureViews() noexcept;
    [[nodiscard]] ExternalViewCacheStats ExternalViewStats() const noexcept;
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice,
                                            IReadbackProvider* readbackProvider = nullptr) noexcept;
    [[nodiscard]] bool IsDeviceLost() const noexcept { return m_deviceLost; }

    [[nodiscard]] Result<void> Resize(uint32_t width, uint32_t height) noexcept;
    void ConfigureGraphics(render::Graphics2D& graphics) const noexcept;

    // Consumes deterministic JobSystem per-actor visibility/AABB results before scene extraction & submission.
    void ApplyJobVisibilityResults(Span<const ActorVisibilityResult> results, uint64_t visibilityHash) noexcept;
    [[nodiscard]] uint32_t FilterVisibleBindings(Span<const render::FrozenSpriteRecord> candidates,
                                                 Span<const uint32_t> candidateActorIndices,
                                                 Span<render::FrozenSpriteRecord> outVisible) noexcept;
    [[nodiscard]] uint32_t LastJobVisibleSprites() const noexcept { return m_jobVisibleSprites; }
    [[nodiscard]] uint32_t LastJobCulledSprites() const noexcept { return m_jobCulledSprites; }
    [[nodiscard]] uint64_t LastVisibilityHash() const noexcept { return m_visibilityHash; }

    // Normal presentation path: compiles Batcher2D and submits via Batcher2D::SubmitToDevice
    // with completeFinalSubmission=false (0 WaitIdle calls, 0 implicit readback).
    [[nodiscard]] Result<void> RenderFrame(const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                           rhi::ColorF clearColor, RenderFrameStats* outStats = nullptr,
                                           rhi::TextureViewHandle overrideColorView = {},
                                           Result<void> (*beforeUpload)(void*) noexcept = nullptr,
                                           void* prepareCtx = nullptr) noexcept;

    // Includes a successfully submitted prefix of a failed main frame, if any.
    [[nodiscard]] rhi::SubmissionToken LastSubmissionToken() const noexcept;

    // On-demand readback API (strictly opt-in; never invoked on normal present frames).
    void RequestReadback() noexcept { m_readbackPending = true; }
    void CancelPendingReadback() noexcept { m_readbackPending = false; }
    [[nodiscard]] bool HasPendingReadback() const noexcept { return m_readbackPending; }
    void SetReadbackProvider(IReadbackProvider* provider) noexcept { m_readbackProvider = provider; }

    // Synchronizes GPU and reads back the offscreen color texture into tightly-packed top-left RGBA8.
    [[nodiscard]] Result<void> ReadbackRGBA8(Span<uint8_t> outRgba) noexcept;
    [[nodiscard]] Result<bool> ConsumePendingReadback(Span<uint8_t> outRgba) noexcept;

    // TD-020: Path A / Path B (modal backdrop blur) / Path C (world vs full-frame capture) controls.
    void SetModalBackdropBlurEnabled(bool enabled) noexcept;
    [[nodiscard]] bool IsModalBackdropBlurEnabled() const noexcept;
    void SetModalBackdropActive(bool active) noexcept;
    [[nodiscard]] bool IsModalBackdropActive() const noexcept;
    void SetPassMergingEnabled(bool enabled) noexcept;
    [[nodiscard]] bool IsPassMergingEnabled() const noexcept;
    void RequestWorldCapture() noexcept;
    void RequestFullFrameCapture() noexcept;
    void CancelPendingCaptures() noexcept;
    [[nodiscard]] bool HasPendingWorldCapture() const noexcept;
    [[nodiscard]] bool HasPendingFullFrameCapture() const noexcept;
    [[nodiscard]] bool HasCapturedWorldFrame() const noexcept;
    [[nodiscard]] bool HasCapturedFullFrame() const noexcept;
    [[nodiscard]] Result<void> ReadbackWorldCaptureRGBA8(Span<uint8_t> outRgba) noexcept;
    [[nodiscard]] Result<void> ReadbackFullFrameCaptureRGBA8(Span<uint8_t> outRgba) noexcept;
    [[nodiscard]] FramePathTelemetry LastFramePathTelemetry() const noexcept;

    // Wave 11 (C10): Optional deterministic world QuantizedYSort & live BatchBreakStats.
    // When unset (default), RenderFrame uses Batcher2D::Compile with exact default painter order.
    // Rejects non-finite bounds or minY >= maxY fail-closed without mutating active state.
    [[nodiscard]] Result<void> SetWorldYSortRange(float minY, float maxY, bool invertY = false) noexcept;
    void ClearWorldYSortRange() noexcept;
    [[nodiscard]] bool IsWorldYSortEnabled() const noexcept;
    [[nodiscard]] render::YSortRange2D WorldYSortRange() const noexcept;
    [[nodiscard]] render::BatchBreakStats QueryLastBatchBreakStats() const noexcept;

    // TD-030: Dynamic offscreen render target execution (0 WaitIdle, clamped viewport, real RHI pass).
    // Record and freeze data for whole-frame validation. Only the beforeUpload callback
    // may submit a prepared target. Discard releases all unsubmitted candidates.
    [[nodiscard]] Result<void> PrepareOffscreenTarget(
        rhi::TextureHandle targetTex, uint32_t targetWidth, uint32_t targetHeight,
        const Mat3& worldToTargetPixel, rhi::Rect2D clampedViewport, rhi::ColorF clearColor,
        const render::Graphics2D& graphics, render::Batcher2D& batcher,
        uint32_t* outDrawCalls = nullptr, bool skipDrawsOnEmptyViewport = false) noexcept;
    [[nodiscard]] Result<rhi::SubmissionToken> SubmitPreparedOffscreenTarget(rhi::TextureHandle targetTex) noexcept;
    void DiscardPreparedOffscreenTargets() noexcept;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    void FailNextOffscreenBindingForTest() const noexcept;
#endif
    [[nodiscard]] Result<void> ReadbackTextureRGBA8(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                                    Span<uint8_t> outRgba) noexcept;

    // External sprite texture loading (PNG file, PNG byte stream, raw RGBA8 pixels, or C12 CookedBundle).
    // All paths unify through C12 AssetManager + Hydration monotonic versions, leases & reader/fence retirement.
    // On any error (missing file, corrupt/truncated PNG, bad dimensions, corrupt/incomplete CookedBundle),
    // returns Err (NEVER silently falls back to bare PNG) and leaves the previous active texture intact.
    [[nodiscard]] Result<void> LoadExternalSpriteTexture(const char* pngPath) noexcept;
    [[nodiscard]] Result<void> LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t> pngBytes) noexcept;
    [[nodiscard]] Result<void> LoadExternalSpriteTextureRGBA8(uint32_t width, uint32_t height,
                                                              Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> LoadCookedSpriteBundle(StringView manifestJson, uint64_t rootGuid,
                                                      Span<const CookedArtifactBlob> blobs) noexcept;

    // Multi-texture project asset registry (RFC-0012 §5.1: >= 4 independent textures/atlases with AtlasView UV).
    // Owner thread between frames. Mark obsolete IDs before adding new IDs at capacity.
    // The returned candidate handles are private until Commit. Any failed Prepare
    // poisons this batch and Rollback (or Commit) then drops all its candidates.
    [[nodiscard]] Result<void> BeginProjectTextureBatch() noexcept;
    [[nodiscard]] Result<rhi::TextureHandle> PrepareProjectTextureRGBA8(
        uint64_t assetId, uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels,
        bool premultiplied = false) noexcept;
    [[nodiscard]] Result<void> PrepareProjectTextureRemoval(uint64_t assetId) noexcept;
    void CommitProjectTextureBatch() noexcept;
    void RollbackProjectTextureBatch() noexcept;
    [[nodiscard]] bool ProjectTextureAt(uint32_t index, uint64_t& assetId, uint32_t& width, uint32_t& height,
                                        rhi::TextureHandle& texture) const noexcept;
    [[nodiscard]] Result<void> RegisterProjectTextureRGBA8(uint64_t assetId, uint32_t width, uint32_t height,
                                                           Span<const uint8_t> rgbaPixels,
                                                           bool premultiplied = false) noexcept;
    [[nodiscard]] Result<void> UnregisterProjectTexture(uint64_t assetId) noexcept;
    [[nodiscard]] rhi::TextureHandle ResolveProjectTexture(uint64_t assetId) const noexcept;
    [[nodiscard]] bool IsProjectTexturePremultiplied(uint64_t assetId) const noexcept;
    [[nodiscard]] uint32_t ProjectTextureCount() const noexcept;

    // Explicit staged sprite upload & reader-lease controls (C12-01 stale upload & reader/fence retirement).
    [[nodiscard]] Result<StagedSpriteUploadTicket> StageExternalSpriteUploadRGBA8(
        uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels) noexcept;
    [[nodiscard]] Result<void> FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept;
    void AcquireSpriteReaderLease() noexcept;
    void ReleaseSpriteReaderLease() noexcept;
    void ReclaimRetiredTextures() noexcept;
    [[nodiscard]] AssetTextureStateInfo AssetTextureState() const noexcept;

    // C08-01 built-in 4 pipelines accounting, project warmup manifest & WarmupPipelineIndex lookup.
    [[nodiscard]] Result<void> LoadShaderWarmupManifest(StringView manifestJson,
                                                        Span<const StringView> requiredVariantKeys = {},
                                                        Span<const uint8_t> projectBundleBytes = {},
                                                        bool rejectStaleDiskCache = true) noexcept;
    [[nodiscard]] ShaderWarmupStats LastShaderWarmupStats() const noexcept;

    // C09-01 RenderGraph + C10-01 BatchFrames2D telemetry & fault injection hooks.
    void SetRenderGraphFaultMode(RenderGraphFaultMode mode) noexcept;
    [[nodiscard]] RenderGraphFaultMode GetRenderGraphFaultMode() const noexcept;
    [[nodiscard]] RenderGraphTelemetry LastRenderGraphTelemetry() const noexcept;
    [[nodiscard]] bool IsBufferValidInTracker(rhi::BufferHandle buffer) const noexcept;
    [[nodiscard]] uint32_t DeviceGeneration() const noexcept { return m_deviceGeneration; }

    [[nodiscard]] uint32_t Width() const noexcept { return m_width; }
    [[nodiscard]] uint32_t Height() const noexcept { return m_height; }
    [[nodiscard]] uint32_t WaitIdleCallCount() const noexcept { return m_waitIdleCalls; }
    [[nodiscard]] uint32_t ReadbackCount() const noexcept { return m_readbackCount; }
    [[nodiscard]] bool HasExternalSpriteTexture() const noexcept { return m_externalSpriteLoaded; }
    [[nodiscard]] uint32_t SpriteAtlasWidth() const noexcept { return m_spriteAtlasWidth; }
    [[nodiscard]] uint32_t SpriteAtlasHeight() const noexcept { return m_spriteAtlasHeight; }
    [[nodiscard]] uint64_t TrackedGpuResourceBytes() const noexcept;
    [[nodiscard]] rhi::TextureHandle ColorTexture() const noexcept { return m_colorTex; }
    [[nodiscard]] rhi::TextureViewHandle ColorView() const noexcept { return m_colorView; }
    [[nodiscard]] rhi::TextureHandle WhiteTexture() const noexcept { return m_whiteTex; }
    [[nodiscard]] rhi::TextureHandle SpriteAtlasTexture() const noexcept { return m_spriteAtlasTex; }
    [[nodiscard]] rhi::TextureHandle ParticleTexture() const noexcept { return m_particleTex; }
    [[nodiscard]] rhi::TextureHandle TrailTexture() const noexcept { return m_trailTex; }
    [[nodiscard]] rhi::SamplerHandle NearestSampler() const noexcept { return m_nearestSampler; }
    [[nodiscard]] rhi::SamplerHandle LinearSampler() const noexcept { return m_linearSampler; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadAlphaPipeline() const noexcept { return m_quadAlphaPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadPremulPipeline() const noexcept { return m_quadPremulPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadOpaquePipeline() const noexcept { return m_quadOpaquePipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadAdditivePipeline() const noexcept { return m_quadAdditivePipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadMultiplyPipeline() const noexcept { return m_quadMultiplyPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshAlphaPipeline() const noexcept { return m_meshAlphaPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshPremulPipeline() const noexcept { return m_meshPremulPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshOpaquePipeline() const noexcept { return m_meshOpaquePipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshAdditivePipeline() const noexcept { return m_meshAdditivePipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshMultiplyPipeline() const noexcept { return m_meshMultiplyPipeline; }
    [[nodiscard]] bool LastFrameUsedDirectTarget() const noexcept { return m_lastFrameDirectTarget; }
    [[nodiscard]] size_t TrackedStateResourceCount() const noexcept;

private:
    friend struct Runtime2DAppImpl;
    [[nodiscard]] Result<void> MarkColorTargetImpl(rhi::TextureHandle texture, uint32_t sampledSide) noexcept;
    friend class Runtime2DApp;
    // Reserve the new target before the last fallible host operation. On
    // rejection, only the unpublished candidate is eligible for retirement.
    using ResizeCommit = Result<void> (*)(void*) noexcept;
    [[nodiscard]] Result<void> ResizeWithCommit(uint32_t width, uint32_t height, ResizeCommit commit,
                                                 void* context) noexcept;
    [[nodiscard]] bool TrimAssetCache(AssetTrimReport& report) noexcept;
    [[nodiscard]] Result<void> ValidateReplacementDevice(const rhi::IDevice* newDevice) const noexcept;
    void BindWorldProjection(uint16_t canvas, const Mat3& toScreen) noexcept;
    void SetScreenCanvasId(uint16_t screenCanvasId) noexcept;
    void RecordOffscreenFrameStats(uint32_t targetsRendered, uint32_t passCount, uint32_t submitCount,
                                   uint64_t cpuRenderNs) noexcept;
    void SetRuntimeAppLifecycleHooks(
        void* ctx,
        Result<void> (*onRebound)(void* ctx, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept,
        void (*onLost)(void* ctx) noexcept, void (*onShutdown)(void* ctx) noexcept) noexcept;
    struct FrameBuffers {
        rhi::BufferHandle instanceBuf{};
        size_t instanceCapBytes = 0u;
        rhi::BufferHandle meshVertBuf{};
        size_t meshVertCapBytes = 0u;
        rhi::BufferHandle meshIdx16Buf{};
        size_t meshIdx16CapBytes = 0u;
        rhi::BufferHandle meshIdx32Buf{};
        size_t meshIdx32CapBytes = 0u;
        rhi::BufferHandle viewportUbo{};
        rhi::BindGroupHandle viewportBg{};
        bool uboDirty = true;
        bool uboValidInTracker = false;
        bool instanceValidInTracker = false;
        bool meshVertValidInTracker = false;
        bool meshIdx16ValidInTracker = false;
        bool meshIdx32ValidInTracker = false;
        rhi::SubmissionToken inFlightToken{};
    };

    [[nodiscard]] Result<void> CreateDeviceResources() noexcept;
    void DestroyDeviceResources(bool issueDestroyCalls) noexcept;
    [[nodiscard]] Result<void> CreateOffscreenTargetHandles(uint32_t width, uint32_t height,
                                                            rhi::TextureHandle& outTex,
                                                            rhi::TextureViewHandle& outView) noexcept;
    [[nodiscard]] Result<void> CreateOffscreenTarget(uint32_t width, uint32_t height) noexcept;
    void DestroyOffscreenTarget() noexcept;
    [[nodiscard]] Result<void> UploadTextureRGBA8(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                                  Span<const uint8_t> pixels) noexcept;
    [[nodiscard]] Result<void> EnsureSlotBuffer(rhi::BufferHandle& buf, size_t& capBytes, size_t neededBytes,
                                                rhi::BufferUsage usage, const char* label) noexcept;
    [[nodiscard]] Result<rhi::TextureViewHandle> ResolveViewForFrame(rhi::TextureHandle texture,
                                                                     bool* outNewlyCreated = nullptr) noexcept;

    AllocatorContext m_allocator{};
    rhi::IDevice* m_device = nullptr;
    IReadbackProvider* m_readbackProvider = nullptr;
    uint32_t m_width = 0u;
    uint32_t m_height = 0u;
    uint32_t m_maxTextureSlots = 4u;
    rhi::Format m_colorFormat = rhi::Format::RGBA8Unorm;
    bool m_createOffscreenTarget = true;
    bool m_initialized = false;
    bool m_deviceLost = false;
    bool m_readbackPending = false;

    uint32_t m_frameCursor = 0u;
    uint32_t m_waitIdleCalls = 0u;
    uint32_t m_readbackCount = 0u;
    bool m_externalSpriteLoaded = false;
    uint32_t m_spriteAtlasWidth = 0u;
    uint32_t m_spriteAtlasHeight = 0u;
    Array<uint8_t> m_spriteUploadScratch;

    rhi::TextureHandle m_colorTex{};
    rhi::TextureViewHandle m_colorView{};
    rhi::TextureHandle m_whiteTex{};
    rhi::TextureViewHandle m_whiteView{};
    rhi::TextureHandle m_spriteAtlasTex{};
    rhi::TextureViewHandle m_spriteAtlasView{};
    rhi::TextureHandle m_particleTex{};
    rhi::TextureViewHandle m_particleView{};
    rhi::TextureHandle m_trailTex{};
    rhi::TextureViewHandle m_trailView{};

    rhi::SamplerHandle m_nearestSampler{};
    rhi::SamplerHandle m_linearSampler{};
    rhi::BindGroupLayoutHandle m_quadTexBgl{};
    rhi::BindGroupLayoutHandle m_meshTexBgl{};
    rhi::BindGroupLayoutHandle m_viewportBgl{};
    rhi::PipelineLayoutHandle m_quadPipeLayout{};
    rhi::PipelineLayoutHandle m_meshPipeLayout{};
    rhi::ShaderModuleHandle m_quadVs{};
    rhi::ShaderModuleHandle m_quadFs{};
    rhi::ShaderModuleHandle m_meshVs{};
    rhi::ShaderModuleHandle m_meshFs{};

    rhi::RenderPipelineHandle m_quadAlphaPipeline{};
    rhi::RenderPipelineHandle m_quadPremulPipeline{};
    rhi::RenderPipelineHandle m_quadOpaquePipeline{};
    rhi::RenderPipelineHandle m_quadAdditivePipeline{};
    rhi::RenderPipelineHandle m_quadMultiplyPipeline{};
    rhi::RenderPipelineHandle m_meshAlphaPipeline{};
    rhi::RenderPipelineHandle m_meshPremulPipeline{};
    rhi::RenderPipelineHandle m_meshOpaquePipeline{};
    rhi::RenderPipelineHandle m_meshAdditivePipeline{};
    rhi::RenderPipelineHandle m_meshMultiplyPipeline{};
    bool m_lastFrameDirectTarget = false;

    FrameBuffers m_slots[kFrameSlots]{};

    // Latest JobSystem visibility pass consumed by FilterVisibleBindings / RenderFrame (supports >= 200 actors).
    Array<ActorVisibilityResult> m_visibilityResults;
    uint32_t m_visibilityCount = 0u;
    uint32_t m_jobVisibleSprites = 0u;
    uint32_t m_jobCulledSprites = 0u;
    uint64_t m_visibilityHash = 0u;
    bool m_hasJobVisibility = false;

    uint32_t m_deviceGeneration = 0u;
    Renderer2DImpl* m_impl = nullptr;
};

class Runtime2DApp;

// TD-020 formal Runtime2D Path B modal backdrop blur & Path C world/full-frame capture facade.
[[nodiscard]] Result<void> SetRuntimeModalBackdropBlurEnabled(Runtime2DApp& app, bool enabled) noexcept;
[[nodiscard]] bool IsRuntimeModalBackdropBlurEnabled(const Runtime2DApp& app) noexcept;
void SetRuntimePassMergingEnabled(Runtime2DApp& app, bool enabled) noexcept;
[[nodiscard]] Result<void> RequestRuntimeWorldCapture(Runtime2DApp& app) noexcept;
[[nodiscard]] Result<void> RequestRuntimeFullFrameCapture(Runtime2DApp& app) noexcept;
[[nodiscard]] bool HasRuntimeCapturedWorldFrame(const Runtime2DApp& app) noexcept;
[[nodiscard]] bool HasRuntimeCapturedFullFrame(const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<void> ReadbackRuntimeWorldCaptureRGBA8(Runtime2DApp& app, Span<uint8_t> outRgba) noexcept;
[[nodiscard]] Result<void> ReadbackRuntimeFullFrameCaptureRGBA8(Runtime2DApp& app, Span<uint8_t> outRgba) noexcept;
[[nodiscard]] FramePathTelemetry QueryRuntimeFramePathTelemetry(const Runtime2DApp& app) noexcept;

// Wave 11 (C10): Formal Runtime2D world QuantizedYSort & live BatchBreakStats facades.
[[nodiscard]] Result<void> SetRuntimeWorldYSortRange(Runtime2DApp& app, float minY, float maxY,
                                                     bool invertY = false) noexcept;
void ClearRuntimeWorldYSortRange(Runtime2DApp& app) noexcept;
[[nodiscard]] bool IsRuntimeWorldYSortEnabled(const Runtime2DApp& app) noexcept;
[[nodiscard]] render::BatchBreakStats QueryRuntimeLastBatchBreakStats(const Runtime2DApp& app) noexcept;

// TD-030 formal Runtime2D dynamic camera-driven offscreen RT & hit-test/recovery facade.
[[nodiscard]] Result<void> SetRuntimeOffscreenTargetCamera(Runtime2DApp& app, uint32_t targetSlot,
                                                           const OffscreenCameraConfig& camera) noexcept;
[[nodiscard]] Result<void> ClearRuntimeOffscreenTargetCamera(Runtime2DApp& app, uint32_t targetSlot) noexcept;
[[nodiscard]] Result<void> ReadbackRuntimeOffscreenTargetRGBA8(Runtime2DApp& app, uint32_t targetSlot,
                                                               Span<uint8_t> outRgba) noexcept;
[[nodiscard]] Result<OffscreenTargetRenderStatus> QueryRuntimeOffscreenTargetStatus(const Runtime2DApp& app,
                                                                                    uint32_t targetSlot) noexcept;
[[nodiscard]] OffscreenRecoveryReport QueryRuntimeOffscreenRecoveryReport(const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<OffscreenSlotHitInfo> HitTestRuntimeNovaViewLogical(const Runtime2DApp& app,
                                                                         Vec2 logicalPoint) noexcept;
[[nodiscard]] Result<OffscreenSlotHitInfo> ClickRuntimeNovaViewLogical(Runtime2DApp& app, Vec2 logicalPoint,
                                                                       uint32_t pointerId = 1u) noexcept;

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void SetRuntimeOffscreenUploadFaultForTest(Runtime2DApp& app, uint32_t targetSlot, bool failNextUpload) noexcept;
void SetRuntimeOffscreenRebuildAllocFaultForTest(Runtime2DApp& app, uint32_t targetSlot,
                                                 bool failNextRebuild) noexcept;
void SetRuntimeOffscreenRebuildOrdinalFaultForTest(Runtime2DApp& app, uint32_t activeTargetOrdinal,
                                                   bool failNextRebuild) noexcept;
#endif

} // namespace nova::runtime2d
