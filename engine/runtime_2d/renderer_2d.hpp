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

// Only slot acquisition can defer presentation. Other capacity errors (including
// BatchFrames2D view or binding exhaustion) must still reach the error path.
inline constexpr char kFrameSlotBackpressureSource[] = "Renderer2D.BatchFrames2D.BeginFrame";

[[nodiscard]] inline bool IsFrameSlotBackpressure(const Error& error) noexcept {
    return error.code == ErrorCode::OutOfCapacity && error.sourceTag == StringView(kFrameSlotBackpressureSource);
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
};

struct Renderer2DImpl;

// Production 2D renderer submitting Graphics2D streams directly through Batcher2D::SubmitToDevice (P0-4).
// - Uses triple-buffered GPU ring slots so normal presentation performs ZERO WaitIdle() calls.
// - Separates normal rendering from explicit on-demand screenshot readback via RequestReadback().
// - Public header strictly hides Vulkan, WebGL2, shader blobs, RmlUi, and STL (ADR-0012).
class Renderer2D {
public:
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
    // - RebindDevice() rebuilds GPU pipelines/buffers/textures (including cached external sprites) on the new device.
    void OnDeviceLost() noexcept;
    void ReleaseExternalTextureViews() noexcept;
    [[nodiscard]] Result<void> RebindDevice(rhi::IDevice* newDevice,
                                            IReadbackProvider* readbackProvider = nullptr) noexcept;
    [[nodiscard]] bool IsDeviceLost() const noexcept { return m_deviceLost; }

    [[nodiscard]] Result<void> Resize(uint32_t width, uint32_t height) noexcept;
    void ConfigureGraphics(render::Graphics2D& graphics) const noexcept;

    // Consumes deterministic JobSystem per-actor visibility/AABB results before scene extraction & submission.
    void ApplyJobVisibilityResults(Span<const ActorVisibilityResult> results, uint64_t visibilityHash) noexcept;
    [[nodiscard]] uint32_t FilterVisibleBindings(Span<const render::SceneSpriteBinding> candidates,
                                                 Span<const uint32_t> candidateActorIndices,
                                                 Span<render::SceneSpriteBinding> outVisible) noexcept;
    [[nodiscard]] uint32_t LastJobVisibleSprites() const noexcept { return m_jobVisibleSprites; }
    [[nodiscard]] uint32_t LastJobCulledSprites() const noexcept { return m_jobCulledSprites; }
    [[nodiscard]] uint64_t LastVisibilityHash() const noexcept { return m_visibilityHash; }

    // Normal presentation path: compiles Batcher2D and submits via Batcher2D::SubmitToDevice
    // with completeFinalSubmission=false (0 WaitIdle calls, 0 implicit readback).
    [[nodiscard]] Result<void> RenderFrame(const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                           rhi::ColorF clearColor, RenderFrameStats* outStats = nullptr,
                                           rhi::TextureViewHandle overrideColorView = {}) noexcept;

    // On-demand readback API (strictly opt-in; never invoked on normal present frames).
    void RequestReadback() noexcept { m_readbackPending = true; }
    void CancelPendingReadback() noexcept { m_readbackPending = false; }
    [[nodiscard]] bool HasPendingReadback() const noexcept { return m_readbackPending; }
    void SetReadbackProvider(IReadbackProvider* provider) noexcept { m_readbackProvider = provider; }

    // Synchronizes GPU and reads back the offscreen color texture into tightly-packed top-left RGBA8.
    [[nodiscard]] Result<void> ReadbackRGBA8(Span<uint8_t> outRgba) noexcept;
    [[nodiscard]] Result<bool> ConsumePendingReadback(Span<uint8_t> outRgba) noexcept;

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
    [[nodiscard]] rhi::RenderPipelineHandle QuadAlphaPipeline() const noexcept { return m_quadAlphaPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle QuadPremulPipeline() const noexcept { return m_quadPremulPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshAlphaPipeline() const noexcept { return m_meshAlphaPipeline; }
    [[nodiscard]] rhi::RenderPipelineHandle MeshPremulPipeline() const noexcept { return m_meshPremulPipeline; }

private:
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

    struct TransientViewEntry {
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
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
    [[nodiscard]] Result<void> UpdateViewportUbo(FrameBuffers& slot) noexcept;
    [[nodiscard]] Result<rhi::TextureViewHandle> ResolveViewForFrame(
        rhi::TextureHandle texture, Array<TransientViewEntry>& transientViews) noexcept;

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
    Array<uint8_t> m_cachedExternalSpriteRgba;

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
    rhi::RenderPipelineHandle m_meshAlphaPipeline{};
    rhi::RenderPipelineHandle m_meshPremulPipeline{};

    FrameBuffers m_slots[kFrameSlots]{};

    // Latest JobSystem visibility pass consumed by FilterVisibleBindings / RenderFrame.
    ActorVisibilityResult m_visibilityResults[kMaxActors]{};
    uint32_t m_visibilityCount = 0u;
    uint32_t m_jobVisibleSprites = 0u;
    uint32_t m_jobCulledSprites = 0u;
    uint64_t m_visibilityHash = 0u;
    bool m_hasJobVisibility = false;

    uint32_t m_deviceGeneration = 0u;
    Renderer2DImpl* m_impl = nullptr;
};

} // namespace nova::runtime2d
