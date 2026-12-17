#include "renderer_2d.hpp"

#include <new>
#include <string.h>

#include "asset_manager.hpp"
#include "batch_frames2d.hpp"
#include "commands/command_encoder.hpp"
#include "cooked_bundle.hpp"
#include "core/render_pipeline.hpp"
#include "core/viewport.hpp"
#include "hydration.hpp"
#include "png_decoder_2d.hpp"
#include "runtime2d_shaders.hpp"
#include "shader/shader_runtime.hpp"
#include "shader/warmup_manifest.hpp"

namespace nova::runtime2d {
namespace {

inline constexpr uint64_t kSpriteAtlasAssetGuid = UINT64_C(0x5232445350520001);
inline constexpr size_t kBindGroupCacheLimit = 128u;
inline constexpr size_t kMaxExternalViewCache = 96u;

[[nodiscard]] Error MakeRendererError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.Renderer2D"), StringView(message), position};
}

template <class T>
[[nodiscard]] Result<void> TakeHandle(Result<T> res, T& out) noexcept {
    if (res.IsErr()) {
        return res.GetError();
    }
    out = res.Value();
    return Result<void>::Success();
}

void BuildWhitePixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    memset(outRgba, 255, static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
}

// Generic 96x96 2x2 procedural sprite atlas (4x 48x48 tiles: hero, collectible, sentinel, solid).
void BuildSpriteAtlasPixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    const uint32_t halfW = w / 2u;
    const uint32_t halfH = h / 2u;
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            uint8_t r = 255u;
            uint8_t g = 255u;
            uint8_t b = 255u;
            uint8_t a = 255u;
            if (x < halfW && y < halfH) {
                const bool border = (x < 4u || y < 4u || x >= halfW - 4u || y >= halfH - 4u);
                const bool core = (x >= 14u && x < 34u && y >= 14u && y < 34u);
                if (border) {
                    r = 250u;
                    g = 224u;
                    b = 72u;
                } else if (core) {
                    r = 96u;
                    g = 248u;
                    b = 148u;
                } else {
                    r = 32u;
                    g = 184u;
                    b = 112u;
                }
            } else if (x >= halfW && y < halfH) {
                const int32_t dx = static_cast<int32_t>(x - halfW) - 24;
                const int32_t dy = static_cast<int32_t>(y) - 24;
                const int32_t adx = dx < 0 ? -dx : dx;
                const int32_t ady = dy < 0 ? -dy : dy;
                if (adx + ady <= 14) {
                    r = 255u;
                    g = 232u;
                    b = 96u;
                } else if (adx + ady <= 21) {
                    r = 64u;
                    g = 216u;
                    b = 255u;
                } else {
                    r = 32u;
                    g = 128u;
                    b = 184u;
                    a = 0u;
                }
            } else if (x < halfW && y >= halfH) {
                const uint32_t ly = y - halfH;
                const bool diag = (((x + ly) / 6u) & 1u) == 0u;
                const bool border = (x < 4u || ly < 4u || x >= halfW - 4u || ly >= halfH - 4u);
                if (border) {
                    r = 255u;
                    g = 148u;
                    b = 56u;
                } else if (diag) {
                    r = 236u;
                    g = 56u;
                    b = 76u;
                } else {
                    r = 168u;
                    g = 32u;
                    b = 56u;
                }
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = a;
        }
    }
}

void BuildParticleAtlasPixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            const uint32_t col = x / 16u;
            const uint32_t row = y / 16u;
            const int32_t lx = static_cast<int32_t>(x % 16u) - 8;
            const int32_t ly = static_cast<int32_t>(y % 16u) - 8;
            const int32_t adx = lx < 0 ? -lx : lx;
            const int32_t ady = ly < 0 ? -ly : ly;
            const int32_t dist2 = lx * lx + ly * ly;
            uint8_t alpha = 0u;
            if (row == 0u && col == 0u) {
                alpha = (adx + ady <= 7) ? 255u : 0u;
            } else if (row == 0u && col == 1u) {
                alpha = (dist2 <= 42) ? 255u : 0u;
            } else if (row == 1u && col == 0u) {
                alpha = (dist2 <= 49 && dist2 >= 12) ? 255u : (dist2 < 12 ? 200u : 0u);
            } else {
                alpha = ((adx <= 3 || ady <= 3) && adx <= 7 && ady <= 7) ? 255u : 0u;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = 255u;
            outRgba[idx + 1u] = 255u;
            outRgba[idx + 2u] = 255u;
            outRgba[idx + 3u] = alpha;
        }
    }
}

void BuildTrailPixels(uint8_t* outRgba, uint32_t w, uint32_t h) noexcept {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            uint8_t r = 240u;
            uint8_t g = 252u;
            uint8_t b = 255u;
            if (y < 4u) {
                r = 128u;
                g = 240u;
                b = 255u;
            } else if (y >= 12u) {
                r = 72u;
                g = 184u;
                b = 255u;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = 255u;
        }
    }
}

struct ViewportUboData {
    float invHalfW = 0.0f;
    float invHalfH = 0.0f;
    float flipV = 0.0f;
    float pad = 0.0f;
};
static_assert(sizeof(ViewportUboData) == 16u);

[[nodiscard]] Result<Array<uint8_t>> PackNrg1Texture(AllocatorContext alloc, uint32_t width, uint32_t height,
                                                     Span<const uint8_t> rgbaPixels) noexcept {
    if (width == 0u || height == 0u || width > 4096u || height > 4096u) {
        return Result<Array<uint8_t>>::Failure(
            MakeRendererError(ErrorCode::InvalidArgument, "invalid NRG1 texture dimensions", 21u));
    }
    const uint64_t expectedBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u;
    if (rgbaPixels.Data() == nullptr || rgbaPixels.Size() != expectedBytes) {
        return Result<Array<uint8_t>>::Failure(
            MakeRendererError(ErrorCode::InvalidArgument, "RGBA8 byte size mismatch", 22u));
    }
    Array<uint8_t> out(alloc);
    const size_t total = static_cast<size_t>(expectedBytes) + 8u;
    if (!out.Reserve(total)) {
        return Result<Array<uint8_t>>::Failure(
            MakeRendererError(ErrorCode::OutOfMemory, "NRG1 payload allocation failed", 22u));
    }
    const uint8_t hdr[8] = {
        'N',
        'R',
        'G',
        '1',
        static_cast<uint8_t>(width & 0xFFu),
        static_cast<uint8_t>((width >> 8u) & 0xFFu),
        static_cast<uint8_t>(height & 0xFFu),
        static_cast<uint8_t>((height >> 8u) & 0xFFu),
    };
    for (uint32_t i = 0u; i < 8u; ++i) {
        (void)out.TryPushBack(hdr[i]);
    }
    for (size_t i = 0u; i < rgbaPixels.Size(); ++i) {
        (void)out.TryPushBack(rgbaPixels.Data()[i]);
    }
    return Result<Array<uint8_t>>::Success(std::move(out));
}

[[nodiscard]] shader::PipelineLookup MakePipelineLookup(StringView canonical) noexcept {
    const uint64_t lo = Fnv1a64(canonical.Data(), canonical.Size());
    const uint64_t hi = Mix64(lo ^ (static_cast<uint64_t>(canonical.Size()) * UINT64_C(0x9E3779B97F4A7C15)));
    return shader::PipelineLookup{lo, hi, canonical};
}

} // namespace

struct Renderer2DImpl {
    struct ExternalViewEntry {
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        uint64_t generation = 0u;
    };

    struct RetiredSpriteEntry {
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        asset::ReadLease lease{};
        rhi::SubmissionToken fenceToken{};
        uint32_t deviceEpoch = 0u;
    };

    struct StagedSpriteRecord {
        bool active = false;
        uint32_t width = 0u;
        uint32_t height = 0u;
        asset::UploadTicket uploadTicket{};
        Array<uint8_t> cachedRgba;
    };

    struct FramePassState {
        rhi::TextureHandle targetTex{};
        rhi::TextureViewHandle targetView{};
        rhi::ColorF clearColor{0.0f, 0.0f, 0.0f, 1.0f};
        const render::Batcher2D* batcher = nullptr;
        rhi::BufferHandle instanceBuf{};
        rhi::BufferHandle meshVertBuf{};
        rhi::BufferHandle meshIdx16Buf{};
        rhi::BufferHandle meshIdx32Buf{};
        rhi::BufferHandle viewportUbo{};
        bool hasInstances = false;
        bool hasMeshVerts = false;
        bool hasMeshIdx16 = false;
        bool hasMeshIdx32 = false;
        rhi::TextureHandle whiteTex{};
        RenderGraphFaultMode faultMode = RenderGraphFaultMode::None;
        render::BatchSubmitResult recordedResult{};
    };

    class ClearTargetPass final : public render::IRenderPass {
    public:
        explicit ClearTargetPass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.PreWorld2D.Clear"); }
        render::PassSlot Slot() const override { return render::PassSlot::PreWorld2D; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->targetTex.IsValid() && m_state->targetView.IsValid();
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r = out.Add(render::PassUsage::ColorAttachmentClear(m_state->targetTex.value, rhi::StoreOp::Store));
            if (r.IsOk() && m_state->faultMode == RenderGraphFaultMode::InjectFeedbackLoopDecl) {
                // Deliberate feedback-loop counterexample: same target texture declared as both
                // color attachment write and fragment sampled read in one pass -> rejected by BuildDependencyGraph.
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->targetTex.value,
                                                                  rhi::PipelineStage::FragmentShader));
            }
            return r;
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            rhi::RenderPassColorAttachment colorAtt{};
            colorAtt.view = m_state->targetView;
            colorAtt.loadOp = rhi::LoadOp::Clear;
            colorAtt.storeOp = rhi::StoreOp::Store;
            colorAtt.clearValue = m_state->clearColor;
            rhi::RenderPassDesc passDesc{};
            passDesc.label = StringView("Runtime2D.PreWorld2D.ClearPass");
            passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
            Result<void> step = ctx.encoder->BeginRenderPass(passDesc);
            if (step.IsOk()) {
                step = ctx.encoder->EndRenderPass();
            }
            return step;
        }

    private:
        FramePassState* m_state = nullptr;
    };

    class Batch2DPass final : public render::IRenderPass {
    public:
        explicit Batch2DPass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.WorldAndUI.Batch2D"); }
        render::PassSlot Slot() const override { return render::PassSlot::World2DTransparent; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->batcher != nullptr && !m_state->batcher->Batches().IsEmpty();
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r = out.Add(render::PassUsage::ColorAttachmentLoad(m_state->targetTex.value, rhi::StoreOp::Store));
            if (r.IsErr()) {
                return r;
            }
            if (m_state->viewportUbo.IsValid()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->viewportUbo.value, rhi::PipelineStage::VertexShader,
                                                          rhi::AccessFlags::UniformRead, 0u, sizeof(ViewportUboData)));
                if (r.IsErr()) {
                    return r;
                }
            }
            if (m_state->hasInstances && m_state->instanceBuf.IsValid()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->instanceBuf.value, rhi::PipelineStage::VertexInput,
                                                          rhi::AccessFlags::VertexBufferRead, 0u, 0u));
                if (r.IsErr()) {
                    return r;
                }
            }
            if (m_state->hasMeshVerts && m_state->meshVertBuf.IsValid()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->meshVertBuf.value, rhi::PipelineStage::VertexInput,
                                                          rhi::AccessFlags::VertexBufferRead, 0u, 0u));
                if (r.IsErr()) {
                    return r;
                }
            }
            if (m_state->hasMeshIdx16 && m_state->meshIdx16Buf.IsValid()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->meshIdx16Buf.value, rhi::PipelineStage::VertexInput,
                                                          rhi::AccessFlags::IndexBufferRead, 0u, 0u));
                if (r.IsErr()) {
                    return r;
                }
            }
            if (m_state->hasMeshIdx32 && m_state->meshIdx32Buf.IsValid()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->meshIdx32Buf.value, rhi::PipelineStage::VertexInput,
                                                          rhi::AccessFlags::IndexBufferRead, 0u, 0u));
                if (r.IsErr()) {
                    return r;
                }
            }

            // Collect deduplicated sampled textures and external buffers referenced by batches.
            // P1-03: Never silently drop over-capacity declarations; fail explicitly with OutOfCapacity.
            rhi::TextureHandle declaredTex[64]{};
            uint32_t declaredTexCount = 0u;
            auto addTex = [&](rhi::TextureHandle t) noexcept -> Result<void> {
                const rhi::TextureHandle resolved = t.IsValid() ? t : m_state->whiteTex;
                if (!resolved.IsValid()) {
                    return Result<void>::Success();
                }
                for (uint32_t i = 0u; i < declaredTexCount; ++i) {
                    if (declaredTex[i] == resolved) {
                        return Result<void>::Success();
                    }
                }
                if (declaredTexCount >= 64u) {
                    return Result<void>::Failure(MakeRendererError(
                        ErrorCode::OutOfCapacity, "pass exceeds 64 distinct sampled texture declarations", 35u));
                }
                declaredTex[declaredTexCount++] = resolved;
                return Result<void>::Success();
            };

            rhi::BufferHandle declaredExtBuf[32]{};
            uint32_t declaredExtBufCount = 0u;
            auto addExtBuf = [&](rhi::BufferHandle b, rhi::AccessFlags access) noexcept -> Result<void> {
                if (!b.IsValid()) {
                    return Result<void>::Success();
                }
                for (uint32_t i = 0u; i < declaredExtBufCount; ++i) {
                    if (declaredExtBuf[i] == b) {
                        return Result<void>::Success();
                    }
                }
                if (declaredExtBufCount >= 32u) {
                    return Result<void>::Failure(MakeRendererError(
                        ErrorCode::OutOfCapacity, "pass exceeds 32 distinct external buffer declarations", 36u));
                }
                declaredExtBuf[declaredExtBufCount++] = b;
                return out.Add(render::PassUsage::BufferRead(b.value, rhi::PipelineStage::VertexInput, access, 0u, 0u));
            };

            const Span<const render::DrawBatch2D> batches = m_state->batcher->Batches();
            for (size_t i = 0u; i < batches.Size(); ++i) {
                const render::DrawBatch2D& b = batches[i];
                if (b.kind == render::Draw2DKind::InstancedQuad48B) {
                    r = addTex(m_state->whiteTex);
                    if (r.IsErr()) {
                        return r;
                    }
                    for (uint32_t s = 0u; s < b.textureSlotCount && s < 4u; ++s) {
                        r = addTex(b.textureSlots[s]);
                        if (r.IsErr()) {
                            return r;
                        }
                    }
                } else {
                    const rhi::TextureHandle srcTex =
                        b.textureSlotCount > 0u ? b.textureSlots[0] : m_state->whiteTex;
                    r = addTex(srcTex);
                    if (r.IsErr()) {
                        return r;
                    }
                    if (b.usesExternalGpuBuffers) {
                        r = addExtBuf(b.externalVertexBuffer, rhi::AccessFlags::VertexBufferRead);
                        if (r.IsErr()) {
                            return r;
                        }
                        r = addExtBuf(b.externalIndexBuffer, rhi::AccessFlags::IndexBufferRead);
                        if (r.IsErr()) {
                            return r;
                        }
                    }
                }
            }

            // Counterexample: omitting a sampled texture declaration must be caught by
            // RenderPipeline::VerifyPassEncodedAccesses BEFORE any WriteBuffer or Submit.
            const uint32_t startIdx =
                (m_state->faultMode == RenderGraphFaultMode::OmitSampledTextureDecl && declaredTexCount > 0u) ? 1u : 0u;
            for (uint32_t i = startIdx; i < declaredTexCount; ++i) {
                r = out.Add(render::PassUsage::SampledTextureRead(declaredTex[i].value,
                                                                  rhi::PipelineStage::FragmentShader));
                if (r.IsErr()) {
                    return r;
                }
            }
            return Result<void>::Success();
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            Result<render::BatchSubmitResult> rec = m_state->batcher->Record(*ctx.encoder);
            if (rec.IsErr()) {
                return rec.GetError();
            }
            m_state->recordedResult = rec.Value();
            return Result<void>::Success();
        }

    private:
        FramePassState* m_state = nullptr;
    };

    explicit Renderer2DImpl(AllocatorContext alloc) noexcept
        : allocator(alloc),
          buildId(alloc),
          clearPass(&passState),
          batchPass(&passState),
          retiredSprites(alloc),
          pipelineKeyStrings(alloc),
          pipelineLookups(alloc),
          cachedWarmupManifestJson(alloc),
          cachedWarmupBundleBytes(alloc) {
        stagedSprite.cachedRgba = Array<uint8_t>(alloc);
    }

    static uint64_t SampleClockStatic(void* raw) noexcept {
        return raw != nullptr ? static_cast<const Renderer2DImpl*>(raw)->SampleClockNs() : 0u;
    }

    uint64_t SampleClockNs() const noexcept {
        if (clockNowNs != nullptr) {
            return clockNowNs(clockContext);
        }
        return ++fallbackClockNs;
    }

    AllocatorContext allocator{};
    String buildId;
    uint64_t sessionId = 1u;
    void* clockContext = nullptr;
    uint64_t (*clockNowNs)(void* ctx) noexcept = nullptr;
    mutable uint64_t fallbackClockNs = 0u;

    // C09 RenderGraph + Viewport + 2-segment pre-reserved encoders/command buffers.
    render::Viewport viewport{};
    render::RenderPipeline renderPipeline;
    render::RenderWorld renderWorld;
    FramePassState passState{};
    ClearTargetPass clearPass;
    Batch2DPass batchPass;
    bool passesRegistered = false;
    uint32_t graphResourceVersion = 1u;
    uint32_t graphFrameIndex = 0u;
    rhi::CommandEncoder segEncoders[2]{};
    rhi::CommandBuffer segCmdBufs[2]{};

    // C10 BatchFrames2D (3-slot ring + bounded bind group cache).
    render::BatchFrames2D batchFrames;
    FixedArray<ExternalViewEntry, kMaxExternalViewCache> externalViews{};
    uint32_t externalViewCount = 0u;
    uint64_t nextExternalViewGen = 100u;
    uint64_t externalSeedScopeId = UINT64_C(0x4000000000000000);

    // C12 AssetManager + Hydration + unified sprite version/lease/retirement.
    Unique<asset::AssetManager> assetManager;
    Unique<asset::Hydration> spriteHydration;
    // AssetManager remembers the last request even if the upload fails. Only the
    // lease committed with the GPU view identifies the currently displayed version.
    uint64_t lastCpuAssetVersion = 0u;
    asset::ReadLease activeSpriteLease{};
    uint64_t spriteViewGen = 1u;
    SpriteAssetSourceKind spriteSourceKind = SpriteAssetSourceKind::Procedural;
    uint32_t spriteActiveReaders = 0u;
    uint64_t spriteReclaimedRetired = 0u;
    uint64_t spriteRejectedStale = 0u;
    uint64_t spriteRejectedCooked = 0u;
    uint32_t spriteCookedClosureCount = 0u;
    StagedSpriteRecord stagedSprite{};
    Array<RetiredSpriteEntry> retiredSprites;
    rhi::SubmissionToken lastSubmittedFrameToken{};

    // C08 ShaderLibrary + WarmupManifest + WarmupPipelineIndex.
    Unique<shader::ShaderLibrary> shaderLibrary;
    shader::WarmupManifest activeWarmupManifest;
    shader::WarmupPipelineIndex pipelineIndex;
    Array<String> pipelineKeyStrings;
    Array<shader::PipelineLookup> pipelineLookups;
    String cachedWarmupManifestJson;
    Array<uint8_t> cachedWarmupBundleBytes;
    ShaderWarmupStats warmupStats{};

    RenderGraphFaultMode faultMode = RenderGraphFaultMode::None;
    RenderGraphTelemetry lastTelemetry{};
};

Result<void> Renderer2D::UploadTextureRGBA8(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                            Span<const uint8_t> pixels) noexcept {
    if (m_device->GetBackendType() == rhi::BackendType::Null) {
        return Result<void>::Success();
    }
    rhi::BufferDesc bd{};
    bd.label = StringView("Runtime2D.TexUpload");
    bd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::CPUToGPU;
    bd.size = pixels.Size();

    rhi::BufferHandle staging{};
    Result<void> step = TakeHandle(m_device->CreateBuffer(bd), staging);
    if (step.IsErr()) {
        return step;
    }

    step = m_device->WriteBuffer(staging, 0u, pixels);
    if (step.IsOk()) {
        rhi::CommandEncoder enc;
        step = enc.Initialize(*m_device, m_allocator, {});
        if (step.IsOk()) {
            rhi::BufferTextureCopy copy{};
            copy.buffer = staging;
            copy.bufferOffset = 0u;
            copy.bytesPerRow = width * 4u;
            copy.rowsPerImage = height;
            copy.texture = texture;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = rhi::Origin3D{0u, 0u, 0u};
            copy.extent = rhi::Extent3D{width, height, 1u};
            step = enc.CopyBufferToTexture(copy);
        }
        if (step.IsOk()) {
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            if (cmd.IsErr()) {
                step = cmd.GetError();
            } else {
                Result<rhi::SubmissionToken> sub = m_device->Submit(cmd.Value());
                if (sub.IsErr()) {
                    step = sub.GetError();
                } else {
                    // One-time static texture init upload completion (not per-frame).
                    step = m_device->WaitIdle();
                }
            }
        } else {
            enc.Abort();
        }
    }

    const Result<void> destroyed = m_device->DestroyBuffer(staging);
    m_device->Poll();
    if (step.IsErr()) {
        return step;
    }
    return destroyed;
}

Result<void> Renderer2D::CreateOffscreenTargetHandles(uint32_t width, uint32_t height,
                                                      rhi::TextureHandle& outTex,
                                                      rhi::TextureViewHandle& outView) noexcept {
    outTex = rhi::TextureHandle{};
    outView = rhi::TextureViewHandle{};
    const uint32_t maxDim = m_device->GetCaps().limits.maxTextureDimension2D;
    if (width == 0u || height == 0u || (maxDim > 0u && (width > maxDim || height > maxDim))) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::OutOfCapacity, "offscreen target exceeds maxTextureDimension2D", 18u));
    }
    rhi::TextureDesc td{};
    td.label = StringView("Runtime2D.ColorTarget");
    td.dimension = rhi::TextureDimension::Dim2D;
    td.format = m_colorFormat;
    td.extent = rhi::Extent3D{width, height, 1u};
    td.mipLevels = 1u;
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;

    Result<void> step = TakeHandle(m_device->CreateTexture(td), outTex);
    if (step.IsOk()) {
        rhi::TextureViewDesc tvd{};
        tvd.label = StringView("Runtime2D.ColorTargetView");
        step = TakeHandle(m_device->CreateTextureView(outTex, tvd), outView);
    }
    if (step.IsErr()) {
        if (outView.IsValid()) {
            (void)m_device->DestroyTextureView(outView);
            outView = rhi::TextureViewHandle{};
        }
        if (outTex.IsValid()) {
            (void)m_device->DestroyTexture(outTex);
            outTex = rhi::TextureHandle{};
        }
        m_device->Poll();
    }
    return step;
}

Result<void> Renderer2D::CreateOffscreenTarget(uint32_t width, uint32_t height) noexcept {
    rhi::TextureHandle nextTex{};
    rhi::TextureViewHandle nextView{};
    Result<void> step = CreateOffscreenTargetHandles(width, height, nextTex, nextView);
    if (step.IsOk()) {
        m_colorTex = nextTex;
        m_colorView = nextView;
    }
    return step;
}

void Renderer2D::DestroyOffscreenTarget() noexcept {
    if (m_device == nullptr) {
        m_colorView = rhi::TextureViewHandle{};
        m_colorTex = rhi::TextureHandle{};
        return;
    }
    if (m_colorView.IsValid()) {
        (void)m_device->DestroyTextureView(m_colorView);
        m_colorView = rhi::TextureViewHandle{};
    }
    if (m_colorTex.IsValid()) {
        (void)m_device->DestroyTexture(m_colorTex);
        m_colorTex = rhi::TextureHandle{};
    }
}

Result<void> Renderer2D::EnsureSlotBuffer(rhi::BufferHandle& buf, size_t& capBytes, size_t neededBytes,
                                          rhi::BufferUsage usage, const char* label) noexcept {
    if (neededBytes == 0u) {
        return Result<void>::Success();
    }
    if (buf.IsValid() && neededBytes <= capBytes) {
        return Result<void>::Success();
    }
    size_t nextCap = capBytes > 0u ? capBytes : 16384u;
    while (nextCap < neededBytes) {
        nextCap *= 2u;
    }
    if (buf.IsValid()) {
        // Deferred deletion safely retires the old buffer once in-flight commands complete (no WaitIdle).
        const Result<void> d = m_device->DestroyBuffer(buf);
        buf = rhi::BufferHandle{};
        capBytes = 0u;
        if (d.IsErr()) {
            return d;
        }
    }
    rhi::BufferDesc bd{};
    bd.label = StringView(label);
    bd.usage = usage | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::CPUToGPU;
    bd.size = static_cast<uint64_t>(nextCap);
    Result<void> step = TakeHandle(m_device->CreateBuffer(bd), buf);
    if (step.IsOk()) {
        capBytes = nextCap;
    }
    return step;
}

Result<void> Renderer2D::UpdateViewportUbo(FrameBuffers& slot) noexcept {
    if (!slot.uboDirty) {
        return Result<void>::Success();
    }
    ViewportUboData data{};
    data.invHalfW = 2.0f / static_cast<float>(m_width);
    data.invHalfH = 2.0f / static_cast<float>(m_height);
    data.flipV = (m_device->GetBackendType() == rhi::BackendType::WebGL2) ? 1.0f : 0.0f;
    data.pad = 0.0f;
    Result<void> wr = m_device->WriteBuffer(
        slot.viewportUbo, 0u, Span<const uint8_t>(reinterpret_cast<const uint8_t*>(&data), sizeof(data)));
    if (wr.IsOk()) {
        slot.uboDirty = false;
    }
    return wr;
}

namespace {

[[nodiscard]] Result<void> RebuildPipelineIndexInternal(Renderer2DImpl& impl, uint32_t deviceEpoch) noexcept {
    impl.pipelineIndex.Reset();
    impl.pipelineKeyStrings.Clear();
    impl.pipelineLookups.Clear();

    const size_t builtinCount = sizeof(shader::kRuntime2DBuiltins) / sizeof(shader::kRuntime2DBuiltins[0]);
    const size_t projCount = impl.activeWarmupManifest.IsLoaded() ? impl.activeWarmupManifest.EntryCount() : 0u;
    const size_t total = builtinCount + projCount;

    if (!impl.pipelineKeyStrings.Reserve(total) || !impl.pipelineLookups.Reserve(total)) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "pipeline index reserve failed", 40u));
    }

    for (size_t i = 0u; i < builtinCount; ++i) {
        String s(impl.allocator);
        if (!s.TryAssign(StringView(shader::kRuntime2DBuiltins[i].name)) ||
            !impl.pipelineKeyStrings.TryPushBack(std::move(s))) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfMemory, "builtin pipeline key alloc failed", 41u));
        }
    }
    for (size_t i = 0u; i < projCount; ++i) {
        const shader::WarmupEntry* entry = impl.activeWarmupManifest.Entry(i);
        if (entry == nullptr) {
            continue;
        }
        String s(impl.allocator);
        if (!s.TryAssign(entry->variantKey.View()) || !impl.pipelineKeyStrings.TryPushBack(std::move(s))) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfMemory, "project pipeline key alloc failed", 42u));
        }
    }
    for (size_t i = 0u; i < impl.pipelineKeyStrings.Size(); ++i) {
        const StringView sv = impl.pipelineKeyStrings.Data()[i].View();
        (void)impl.pipelineLookups.TryPushBack(MakePipelineLookup(sv));
    }

    Result<void> built = impl.pipelineIndex.Build(impl.allocator, impl.pipelineLookups.AsSpan(), deviceEpoch);
    if (built.IsErr()) {
        return built;
    }
    impl.warmupStats.builtinPipelinesRequired = static_cast<uint32_t>(builtinCount);
    impl.warmupStats.builtinPipelinesCreated = static_cast<uint32_t>(builtinCount);
    impl.warmupStats.pipelineIndexEntries = static_cast<uint32_t>(impl.pipelineLookups.Size());
    impl.warmupStats.deviceEpoch = deviceEpoch;
    return Result<void>::Success();
}

[[nodiscard]] rhi::BackendType EffectiveShaderTargetBackend(rhi::BackendType deviceBackend) noexcept {
    if (deviceBackend != rhi::BackendType::Null) {
        return deviceBackend;
    }
#if defined(__EMSCRIPTEN__)
    return rhi::BackendType::WebGL2;
#else
    return rhi::BackendType::Vulkan;
#endif
}

[[nodiscard]] shader::DiskCacheIdentity MakeRuntimeDiskCacheIdentity(const Renderer2DImpl& impl,
                                                                     rhi::IDevice& device) noexcept {
    shader::DiskCacheIdentity id{};
    id.gpuVendorId = 0x4E56u; // Non-zero runtime identity required by DiskCacheHeader::MatchesRuntime.
    id.deviceId = 0x2204u;
    id.driverVersion = StringView("1.0.0");
    id.backendType = EffectiveShaderTargetBackend(device.GetBackendType());
    id.engineCacheVersion = 1u;
    id.buildId = impl.buildId.View();
    return id;
}

[[nodiscard]] Result<void> InitializeShaderLibraryInternal(Renderer2DImpl& impl, rhi::IDevice& device) noexcept {
    impl.shaderLibrary = MakeUnique<shader::ShaderLibrary>(impl.allocator);
    if (!impl.shaderLibrary) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "ShaderLibrary alloc failed", 43u));
    }
    const rhi::BackendType effectiveBackend = EffectiveShaderTargetBackend(device.GetBackendType());
    shader::ShaderLibraryConfig cfg{};
    cfg.targetBackend = effectiveBackend;
    cfg.missingPolicy = shader::MissingVariantPolicy::StrictFail;
    cfg.verifyPayloadDigestOnLoad = true;
    cfg.diskCacheIdentity = MakeRuntimeDiskCacheIdentity(impl, device);
    return impl.shaderLibrary->Initialize(impl.allocator, device, cfg);
}

[[nodiscard]] Result<asset::UploadTicket> BeginSpriteUpload(Renderer2DImpl& impl,
                                                            Span<const uint8_t> nrg1Bytes) noexcept {
    if (impl.lastCpuAssetVersion == UINT64_MAX) {
        return MakeRendererError(ErrorCode::OutOfCapacity, "sprite asset version exhausted", 44u);
    }
    const asset::AssetKey key{kSpriteAtlasAssetGuid, asset::AssetType::Texture, 0u};
    const asset::Content content{++impl.lastCpuAssetVersion, static_cast<uint32_t>(nrg1Bytes.Size()),
                                 Fnv1a64(nrg1Bytes.Data(), nrg1Bytes.Size())};

    Result<asset::VisualRequest> req = impl.spriteHydration->RequestTexture(key, content);
    if (req.IsErr()) {
        return req.GetError();
    }
    // RequestTexture has superseded any pending transfer, even if Publish or Upload fails below.
    impl.stagedSprite.active = false;
    impl.stagedSprite.cachedRgba.Reset();
    const asset::LoadTicket ticket = req.Value().request.subscription.ticket;
    if (req.Value().request.started) {
        Result<void> comp = impl.assetManager->Complete(ticket, nrg1Bytes);
        if (comp.IsErr()) {
            return comp.GetError();
        }
        Result<void> pub = impl.assetManager->Publish(ticket);
        if (pub.IsErr()) {
            return pub.GetError();
        }
    }
    return impl.spriteHydration->Upload();
}

[[nodiscard]] Result<void> WaitForSpriteUpload(rhi::IDevice& device, rhi::SubmissionToken token) noexcept {
    device.Poll();
    return device.IsComplete(token) ? Result<void>::Success() : device.WaitIdle();
}

[[nodiscard]] Result<void> FinishSpriteUpload(Renderer2DImpl& impl, rhi::IDevice& device, asset::UploadTicket ticket,
                                              rhi::TextureHandle& outTex, rhi::TextureViewHandle& outView,
                                              asset::ReadLease& outLease) noexcept {
    Result<void> fin = impl.spriteHydration->Finish(ticket);
    if (fin.IsErr()) {
        return fin;
    }
    const rhi::TextureHandle newTex = impl.spriteHydration->Visual();
    if (!newTex.IsValid()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidHandle, "hydrated visual texture invalid", 45u));
    }
    rhi::TextureViewDesc tvd{};
    tvd.label = StringView("Runtime2D.HydratedSpriteAtlasView");
    Result<rhi::TextureViewHandle> tv = device.CreateTextureView(newTex, tvd);
    if (tv.IsErr()) {
        return tv.GetError();
    }
    const asset::AssetHandle<asset::Texture> handle{ticket.cpu.index, ticket.cpu.generation};
    Result<asset::ReadLease> lease = impl.assetManager->Acquire(handle);
    if (lease.IsErr()) {
        (void)device.DestroyTextureView(tv.Value());
        return lease.GetError();
    }

    outTex = newTex;
    outView = tv.Value();
    outLease = std::move(lease.Value());
    return Result<void>::Success();
}

[[nodiscard]] Result<void> PublishSpriteThroughAssetManagerSync(Renderer2DImpl& impl, rhi::IDevice& device,
                                                                Span<const uint8_t> nrg1Bytes,
                                                                SpriteAssetSourceKind sourceKind,
                                                                rhi::TextureHandle& outTex,
                                                                rhi::TextureViewHandle& outView,
                                                                asset::ReadLease& outLease) noexcept {
    Result<asset::UploadTicket> up = BeginSpriteUpload(impl, nrg1Bytes);
    if (up.IsErr()) {
        return up.GetError();
    }
    Result<void> wait = WaitForSpriteUpload(device, up.Value().gpu);
    if (wait.IsErr()) {
        return wait;
    }
    Result<void> fin = FinishSpriteUpload(impl, device, up.Value(), outTex, outView, outLease);
    if (fin.IsOk()) {
        impl.spriteSourceKind = sourceKind;
    }
    return fin;
}

} // namespace

Result<void> Renderer2D::CreateDeviceResources() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2DImpl missing", 1u));
    }

    auto createSampledTex = [&](const char* label, uint32_t w, uint32_t h, rhi::TextureHandle& outTex,
                                rhi::TextureViewHandle& outView) -> Result<void> {
        rhi::TextureDesc td{};
        td.label = StringView(label);
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{w, h, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        Result<void> s = TakeHandle(m_device->CreateTexture(td), outTex);
        if (s.IsOk()) {
            rhi::TextureViewDesc tvd{};
            tvd.label = StringView(label);
            s = TakeHandle(m_device->CreateTextureView(outTex, tvd), outView);
        }
        return s;
    };

    const uint64_t cachedSpriteBytes =
        static_cast<uint64_t>(m_spriteAtlasWidth) * static_cast<uint64_t>(m_spriteAtlasHeight) * 4u;
    const bool restoreExternalSprite = m_externalSpriteLoaded && m_spriteAtlasWidth > 0u && m_spriteAtlasHeight > 0u &&
                                       m_cachedExternalSpriteRgba.Size() == cachedSpriteBytes;
    const uint32_t spriteW = restoreExternalSprite ? m_spriteAtlasWidth : 96u;
    const uint32_t spriteH = restoreExternalSprite ? m_spriteAtlasHeight : 96u;

    Result<void> step = createSampledTex("Runtime2D.WhiteTex", 4u, 4u, m_whiteTex, m_whiteView);
    if (step.IsOk()) {
        step = createSampledTex("Runtime2D.ParticleAtlas", 32u, 32u, m_particleTex, m_particleView);
    }
    if (step.IsOk()) {
        step = createSampledTex("Runtime2D.TrailTex", 16u, 16u, m_trailTex, m_trailView);
    }

    if (step.IsOk()) {
        uint8_t whitePx[4u * 4u * 4u]{};
        BuildWhitePixels(whitePx, 4u, 4u);
        step = UploadTextureRGBA8(m_whiteTex, 4u, 4u, Span<const uint8_t>(whitePx, sizeof(whitePx)));
    }
    if (step.IsOk()) {
        uint8_t partPx[32u * 32u * 4u]{};
        BuildParticleAtlasPixels(partPx, 32u, 32u);
        step = UploadTextureRGBA8(m_particleTex, 32u, 32u, Span<const uint8_t>(partPx, sizeof(partPx)));
    }
    if (step.IsOk()) {
        uint8_t trailPx[16u * 16u * 4u]{};
        BuildTrailPixels(trailPx, 16u, 16u);
        step = UploadTextureRGBA8(m_trailTex, 16u, 16u, Span<const uint8_t>(trailPx, sizeof(trailPx)));
    }

    // C12-01: Initialize/Rebuild AssetManager + Hydration and hydrate active sprite texture onto current device.
    if (step.IsOk()) {
        if (!m_impl->assetManager) {
            asset::Domain domain{m_impl->sessionId != 0u ? m_impl->sessionId : 1u, 1u, 1u};
            asset::Limits limits{};
            limits.maxBytes = 64u * 1024u * 1024u;
            limits.pendingBytes = 64u * 1024u * 1024u;
            limits.maxDimension = 4096u;
            m_impl->assetManager = MakeUnique<asset::AssetManager>(m_allocator, m_allocator, domain, asset::ReadSource{},
                                                                   limits);
            if (!m_impl->assetManager || !m_impl->assetManager->IsValid()) {
                step = Result<void>::Failure(
                    MakeRendererError(ErrorCode::OutOfMemory, "AssetManager initialization failed", 46u));
            }
        }
        if (step.IsOk()) {
            m_impl->spriteHydration.Reset();
            m_impl->spriteHydration = MakeUnique<asset::Hydration>(m_allocator, m_allocator, *m_impl->assetManager);
            if (!m_impl->spriteHydration) {
                step = Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "Hydration alloc failed", 47u));
            }
        }
        if (step.IsOk()) {
            step = m_impl->spriteHydration->Rebuild(*m_device);
        }
        if (step.IsOk()) {
            if (restoreExternalSprite) {
                Result<Array<uint8_t>> packed =
                    PackNrg1Texture(m_allocator, spriteW, spriteH, m_cachedExternalSpriteRgba.AsSpan());
                if (packed.IsErr()) {
                    step = packed.GetError();
                } else {
                    asset::ReadLease nextLease{};
                    step = PublishSpriteThroughAssetManagerSync(*m_impl, *m_device, packed.Value().AsSpan(),
                                                                m_impl->spriteSourceKind, m_spriteAtlasTex,
                                                                m_spriteAtlasView, nextLease);
                    if (step.IsOk()) {
                        m_impl->activeSpriteLease = std::move(nextLease);
                        ++m_impl->spriteViewGen;
                    }
                }
            } else {
                uint8_t atlasPx[96u * 96u * 4u]{};
                BuildSpriteAtlasPixels(atlasPx, 96u, 96u);
                Result<Array<uint8_t>> packed =
                    PackNrg1Texture(m_allocator, 96u, 96u, Span<const uint8_t>(atlasPx, sizeof(atlasPx)));
                if (packed.IsErr()) {
                    step = packed.GetError();
                } else {
                    asset::ReadLease nextLease{};
                    step = PublishSpriteThroughAssetManagerSync(*m_impl, *m_device, packed.Value().AsSpan(),
                                                                SpriteAssetSourceKind::Procedural, m_spriteAtlasTex,
                                                                m_spriteAtlasView, nextLease);
                    if (step.IsOk()) {
                        m_impl->activeSpriteLease = std::move(nextLease);
                        m_spriteAtlasWidth = 96u;
                        m_spriteAtlasHeight = 96u;
                        m_externalSpriteLoaded = false;
                        ++m_impl->spriteViewGen;
                    }
                }
            }
        }
    }

    if (step.IsOk() && m_createOffscreenTarget) {
        step = CreateOffscreenTarget(m_width, m_height);
    }

    if (step.IsOk()) {
        rhi::SamplerDesc sd{};
        sd.label = StringView("Runtime2D.NearestSampler");
        sd.minFilter = rhi::FilterMode::Nearest;
        sd.magFilter = rhi::FilterMode::Nearest;
        sd.addressU = rhi::AddressMode::ClampToEdge;
        sd.addressV = rhi::AddressMode::ClampToEdge;
        step = TakeHandle(m_device->CreateSampler(sd), m_nearestSampler);
    }

    // Group 0: textures + samplers; Group 1: ViewportParams UBO.
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry quadEntries[8] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {2u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {3u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {4u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {5u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {6u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            {7u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        step = TakeHandle(
            m_device->CreateBindGroupLayout(
                {StringView("Runtime2D.QuadTexBGL"), 0u, Span<const rhi::BindingLayoutEntry>(quadEntries, 8u)}),
            m_quadTexBgl);
    }
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry meshEntries[2] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        step = TakeHandle(
            m_device->CreateBindGroupLayout(
                {StringView("Runtime2D.MeshTexBGL"), 0u, Span<const rhi::BindingLayoutEntry>(meshEntries, 2u)}),
            m_meshTexBgl);
    }
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry vpEntry{0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex, 1u};
        step = TakeHandle(
            m_device->CreateBindGroupLayout(
                {StringView("Runtime2D.ViewportBGL"), 1u, Span<const rhi::BindingLayoutEntry>(&vpEntry, 1u)}),
            m_viewportBgl);
    }
    if (step.IsOk()) {
        const rhi::BindGroupLayoutHandle quadGroups[2] = {m_quadTexBgl, m_viewportBgl};
        step = TakeHandle(
            m_device->CreatePipelineLayout(
                {StringView("Runtime2D.QuadPL"), Span<const rhi::BindGroupLayoutHandle>(quadGroups, 2u)}),
            m_quadPipeLayout);
    }
    if (step.IsOk()) {
        const rhi::BindGroupLayoutHandle meshGroups[2] = {m_meshTexBgl, m_viewportBgl};
        step = TakeHandle(
            m_device->CreatePipelineLayout(
                {StringView("Runtime2D.MeshPL"), Span<const rhi::BindGroupLayoutHandle>(meshGroups, 2u)}),
            m_meshPipeLayout);
    }

    if (step.IsOk()) {
        const rhi::BackendType backend = m_device->GetBackendType();
        if (backend == rhi::BackendType::Null) {
            step = TakeHandle(m_device->CreateShaderModule(
                                  {StringView("Runtime2D.QuadVS"), rhi::ShaderStage::Vertex, "main", StringView("vs")}),
                              m_quadVs);
            if (step.IsOk()) {
                step = TakeHandle(m_device->CreateShaderModule({StringView("Runtime2D.QuadFS"),
                                                                rhi::ShaderStage::Fragment, "main", StringView("fs")}),
                                  m_quadFs);
            }
            if (step.IsOk()) {
                step = TakeHandle(m_device->CreateShaderModule({StringView("Runtime2D.MeshVS"),
                                                                rhi::ShaderStage::Vertex, "main", StringView("vs")}),
                                  m_meshVs);
            }
            if (step.IsOk()) {
                step = TakeHandle(m_device->CreateShaderModule({StringView("Runtime2D.MeshFS"),
                                                                rhi::ShaderStage::Fragment, "main", StringView("fs")}),
                                  m_meshFs);
            }
        } else {
#if defined(__EMSCRIPTEN__)
            step = TakeHandle(
                m_device->CreateShaderModule({StringView("Runtime2D.QuadVS"), rhi::ShaderStage::Vertex, "main",
                                              StringView(shaders::kQuadVsGlsl)}),
                m_quadVs);
            if (step.IsOk()) {
                step = TakeHandle(
                    m_device->CreateShaderModule({StringView("Runtime2D.QuadFS"), rhi::ShaderStage::Fragment, "main",
                                                  StringView(shaders::kQuadFsGlsl)}),
                    m_quadFs);
            }
            if (step.IsOk()) {
                step = TakeHandle(
                    m_device->CreateShaderModule({StringView("Runtime2D.MeshVS"), rhi::ShaderStage::Vertex, "main",
                                                  StringView(shaders::kMeshVsGlsl)}),
                    m_meshVs);
            }
            if (step.IsOk()) {
                step = TakeHandle(
                    m_device->CreateShaderModule({StringView("Runtime2D.MeshFS"), rhi::ShaderStage::Fragment, "main",
                                                  StringView(shaders::kMeshFsGlsl)}),
                    m_meshFs);
            }
#else
            step = TakeHandle(
                m_device->CreateShaderModule(
                    {StringView("Runtime2D.QuadVS"), rhi::ShaderStage::Vertex, "vertexMain",
                     StringView(reinterpret_cast<const char*>(shaders::kQuadVsSpv), shaders::kQuadVsSpvSize)}),
                m_quadVs);
            if (step.IsOk()) {
                step = TakeHandle(
                    m_device->CreateShaderModule(
                        {StringView("Runtime2D.QuadFS"), rhi::ShaderStage::Fragment, "fragmentMain",
                         StringView(reinterpret_cast<const char*>(shaders::kQuadFsSpv), shaders::kQuadFsSpvSize)}),
                    m_quadFs);
            }
            if (step.IsOk()) {
                step = TakeHandle(
                    m_device->CreateShaderModule(
                        {StringView("Runtime2D.MeshVS"), rhi::ShaderStage::Vertex, "vertexMain",
                         StringView(reinterpret_cast<const char*>(shaders::kMeshVsSpv), shaders::kMeshVsSpvSize)}),
                    m_meshVs);
            }
            if (step.IsOk()) {
                step = TakeHandle(
                    m_device->CreateShaderModule(
                        {StringView("Runtime2D.MeshFS"), rhi::ShaderStage::Fragment, "fragmentMain",
                         StringView(reinterpret_cast<const char*>(shaders::kMeshFsSpv), shaders::kMeshFsSpvSize)}),
                    m_meshFs);
            }
#endif
        }
    }

    // Create the 4 C08 built-in pipelines using canonical Batcher2D vertex layouts (48B Instance2D & 20B Vertex2D).
    if (step.IsOk()) {
        const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
        const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);

        rhi::ColorTargetState alphaTarget{};
        alphaTarget.format = m_colorFormat;
        alphaTarget.blend.enabled = true;
        alphaTarget.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        alphaTarget.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        rhi::ColorTargetState premulTarget{};
        premulTarget.format = m_colorFormat;
        premulTarget.blend.enabled = true;
        premulTarget.blend.color = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        premulTarget.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        rhi::RenderPipelineDesc qd{};
        qd.label = StringView(shader::kRuntime2DBuiltins[0].name);
        qd.layout = m_quadPipeLayout;
        qd.vertexShader = m_quadVs;
        qd.fragmentShader = m_quadFs;
        qd.vertexLayout = instSpec.Desc();
        qd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        qd.primitive.cullMode = rhi::CullMode::None;
        qd.colorTargets = Span<const rhi::ColorTargetState>(&alphaTarget, 1u);
        step = TakeHandle(m_device->CreateRenderPipeline(qd), m_quadAlphaPipeline);

        if (step.IsOk()) {
            qd.label = StringView(shader::kRuntime2DBuiltins[1].name);
            qd.colorTargets = Span<const rhi::ColorTargetState>(&premulTarget, 1u);
            step = TakeHandle(m_device->CreateRenderPipeline(qd), m_quadPremulPipeline);
        }

        if (step.IsOk()) {
            rhi::RenderPipelineDesc md{};
            md.label = StringView(shader::kRuntime2DBuiltins[2].name);
            md.layout = m_meshPipeLayout;
            md.vertexShader = m_meshVs;
            md.fragmentShader = m_meshFs;
            md.vertexLayout = meshSpec.Desc();
            md.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            md.primitive.cullMode = rhi::CullMode::None;
            md.colorTargets = Span<const rhi::ColorTargetState>(&alphaTarget, 1u);
            step = TakeHandle(m_device->CreateRenderPipeline(md), m_meshAlphaPipeline);

            if (step.IsOk()) {
                md.label = StringView(shader::kRuntime2DBuiltins[3].name);
                md.colorTargets = Span<const rhi::ColorTargetState>(&premulTarget, 1u);
                step = TakeHandle(m_device->CreateRenderPipeline(md), m_meshPremulPipeline);
            }
        }
    }

    // Pre-allocate triple-buffered frame ring resources (zero per-frame WaitIdle!).
    for (uint32_t s = 0u; s < kFrameSlots && step.IsOk(); ++s) {
        FrameBuffers& fb = m_slots[s];
        step = EnsureSlotBuffer(fb.instanceBuf, fb.instanceCapBytes, 256u * sizeof(render::Instance2D),
                                rhi::BufferUsage::Vertex, "Runtime2D.Instances");
        if (step.IsOk()) {
            step = EnsureSlotBuffer(fb.meshVertBuf, fb.meshVertCapBytes, 1024u * sizeof(render::Vertex2D),
                                    rhi::BufferUsage::Vertex, "Runtime2D.MeshVerts");
        }
        if (step.IsOk()) {
            step = EnsureSlotBuffer(fb.meshIdx16Buf, fb.meshIdx16CapBytes, 2048u * sizeof(uint16_t),
                                    rhi::BufferUsage::Index, "Runtime2D.MeshIdx16");
        }
        if (step.IsOk()) {
            step = EnsureSlotBuffer(fb.meshIdx32Buf, fb.meshIdx32CapBytes, 1024u * sizeof(uint32_t),
                                    rhi::BufferUsage::Index, "Runtime2D.MeshIdx32");
        }
        if (step.IsOk()) {
            rhi::BufferDesc uboDesc{};
            uboDesc.label = StringView("Runtime2D.ViewportUBO");
            uboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            uboDesc.memory = rhi::MemoryType::CPUToGPU;
            uboDesc.size = sizeof(ViewportUboData);
            step = TakeHandle(m_device->CreateBuffer(uboDesc), fb.viewportUbo);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry vpBind{0u, rhi::BindGroupResource::FromBuffer(fb.viewportUbo, 0u,
                                                                                    sizeof(ViewportUboData))};
            step = TakeHandle(m_device->CreateBindGroup({StringView("Runtime2D.ViewportBG"), m_viewportBgl,
                                                         Span<const rhi::BindGroupEntry>(&vpBind, 1u)}),
                              fb.viewportBg);
        }
        fb.uboDirty = true;
    }

    // C10-01: Initialize BatchFrames2D (3 frame slots + bounded bind group cache).
    if (step.IsOk()) {
        step = m_impl->batchFrames.Initialize(m_allocator, *m_device, kBindGroupCacheLimit);
    }

    // C09-01: Initialize Viewport + 7-slot RenderPipeline + RenderWorld (once per Renderer2D lifetime;
    // invalidates plan cache on device epoch change).
    if (step.IsOk()) {
        step = m_impl->viewport.SetReferenceExtent(m_width, m_height);
        if (step.IsOk()) {
            step = m_impl->viewport.SetRect(0, 0, m_width, m_height);
        }
        if (step.IsOk()) {
            step = m_impl->viewport.SetTargetExtent(rhi::Extent2D{m_width, m_height});
        }
        if (step.IsOk()) {
            step = m_impl->viewport.SetScale(1.0f);
        }
        if (step.IsOk() && !m_impl->renderWorld.ItemCount()) {
            step = m_impl->renderWorld.Initialize(m_allocator, 16u);
        }
        if (step.IsOk() && !m_impl->renderPipeline.IsInitialized()) {
            step = m_impl->renderPipeline.Initialize(m_allocator, 8u, 64u);
        }
        if (step.IsOk() && !m_impl->passesRegistered) {
            step = m_impl->renderPipeline.RegisterPass(&m_impl->clearPass);
            if (step.IsOk()) {
                step = m_impl->renderPipeline.RegisterPass(&m_impl->batchPass);
            }
            if (step.IsOk()) {
                m_impl->passesRegistered = true;
            }
        }
        if (step.IsOk()) {
            m_impl->renderPipeline.InvalidatePlanCache();
            ++m_impl->graphResourceVersion;
        }
    }

    // C08-01: Initialize ShaderLibrary + WarmupPipelineIndex for built-in 4 pipelines (+ cached project manifest).
    if (step.IsOk()) {
        step = InitializeShaderLibraryInternal(*m_impl, *m_device);
    }
    if (step.IsOk()) {
        step = RebuildPipelineIndexInternal(*m_impl, m_device->GetEpoch());
    }
    if (step.IsOk() && m_impl->activeWarmupManifest.IsLoaded() && !m_impl->cachedWarmupBundleBytes.IsEmpty()) {
        Result<shader::MountReport> mr =
            m_impl->shaderLibrary->MountProjectBundle(m_impl->cachedWarmupBundleBytes.AsSpan(),
                                                      m_impl->activeWarmupManifest);
        if (mr.IsOk()) {
            shader::WarmupReport wr{};
            (void)m_impl->shaderLibrary->WarmupFromManifest(m_impl->activeWarmupManifest,
                                                            shader::WarmupTier::Optional, &wr);
            m_impl->warmupStats.projectEntriesTotal = wr.totalEntries;
            m_impl->warmupStats.projectEntriesWarmed = wr.succeeded;
            m_impl->warmupStats.diskCacheCompatible = wr.diskCacheCompatible;
            m_impl->warmupStats.diskCacheResetRequired = wr.diskCacheResetRequired;
        }
    }

    if (step.IsOk()) {
        ++m_deviceGeneration;
        m_impl->lastTelemetry.deviceGeneration = m_deviceGeneration;
    }

    return step;
}

void Renderer2D::DestroyDeviceResources(bool issueDestroyCalls) noexcept {
    const bool liveDevice = issueDestroyCalls && m_device != nullptr && !m_device->IsLost();
    if (liveDevice) {
        (void)m_device->WaitIdle();
    }

    if (m_impl != nullptr) {
        if (m_impl->renderPipeline.IsInitialized()) {
            m_impl->renderPipeline.AbortFrameSubmission();
            m_impl->renderPipeline.InvalidatePlanCache();
        }

        // Shutdown BatchFrames2D first so all cached bind groups are retired cleanly (or dropped if lost).
        (void)m_impl->batchFrames.Shutdown();

        // Clean external cached views and retired sprite views.
        for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
            if (liveDevice && m_impl->externalViews[i].view.IsValid()) {
                (void)m_device->DestroyTextureView(m_impl->externalViews[i].view);
            }
            m_impl->externalViews[i] = Renderer2DImpl::ExternalViewEntry{};
        }
        m_impl->externalViewCount = 0u;

        for (size_t i = 0u; i < m_impl->retiredSprites.Size(); ++i) {
            Renderer2DImpl::RetiredSpriteEntry& r = m_impl->retiredSprites.Data()[i];
            if (liveDevice && r.deviceEpoch == m_device->GetEpoch()) {
                if (r.view.IsValid()) {
                    (void)m_device->DestroyTextureView(r.view);
                }
                if (r.texture.IsValid() && m_device->GetTextureDesc(r.texture).IsOk()) {
                    (void)m_device->DestroyTexture(r.texture);
                }
            }
            r.texture = rhi::TextureHandle{};
            r.view = rhi::TextureViewHandle{};
            r.lease = {};
        }
        m_impl->retiredSprites.Clear();

        // Invalidate C08 pipeline index and shader library immediately on loss/teardown.
        m_impl->pipelineIndex.Reset();
        if (m_impl->shaderLibrary) {
            m_impl->shaderLibrary->Shutdown();
            m_impl->shaderLibrary.Reset();
        }
        m_impl->warmupStats.builtinPipelinesCreated = 0u;
        m_impl->warmupStats.pipelineIndexEntries = 0u;
        m_impl->warmupStats.deviceEpoch = 0u;
        m_impl->stagedSprite.active = false;
        m_impl->lastSubmittedFrameToken = rhi::SubmissionToken{};

        // Destroy sprite view BEFORE Hydration destroys its owned Visual() texture.
        if (liveDevice && m_spriteAtlasView.IsValid()) {
            (void)m_device->DestroyTextureView(m_spriteAtlasView);
            // A failed view creation after Finish leaves the old atlas live through
            // its view, while Hydration already owns the rejected candidate.
            if (m_spriteAtlasTex.IsValid() &&
                (!m_impl->spriteHydration || m_impl->spriteHydration->Visual() != m_spriteAtlasTex)) {
                (void)m_device->DestroyTexture(m_spriteAtlasTex);
            }
        }
        m_spriteAtlasView = rhi::TextureViewHandle{};
        m_spriteAtlasTex = rhi::TextureHandle{};

        // Destroy Hydration while m_device is still valid so Hydration::~Hydration never sees a dangling pointer.
        m_impl->spriteHydration.Reset();
    }

    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        FrameBuffers& fb = m_slots[s];
        if (liveDevice) {
            if (fb.viewportBg.IsValid()) {
                (void)m_device->DestroyBindGroup(fb.viewportBg);
            }
            if (fb.viewportUbo.IsValid()) {
                (void)m_device->DestroyBuffer(fb.viewportUbo);
            }
            if (fb.instanceBuf.IsValid()) {
                (void)m_device->DestroyBuffer(fb.instanceBuf);
            }
            if (fb.meshVertBuf.IsValid()) {
                (void)m_device->DestroyBuffer(fb.meshVertBuf);
            }
            if (fb.meshIdx16Buf.IsValid()) {
                (void)m_device->DestroyBuffer(fb.meshIdx16Buf);
            }
            if (fb.meshIdx32Buf.IsValid()) {
                (void)m_device->DestroyBuffer(fb.meshIdx32Buf);
            }
        }
        fb = FrameBuffers{};
    }

    if (liveDevice) {
        if (m_meshPremulPipeline.IsValid()) {
            (void)m_device->DestroyRenderPipeline(m_meshPremulPipeline);
        }
        if (m_meshAlphaPipeline.IsValid()) {
            (void)m_device->DestroyRenderPipeline(m_meshAlphaPipeline);
        }
        if (m_quadPremulPipeline.IsValid()) {
            (void)m_device->DestroyRenderPipeline(m_quadPremulPipeline);
        }
        if (m_quadAlphaPipeline.IsValid()) {
            (void)m_device->DestroyRenderPipeline(m_quadAlphaPipeline);
        }
        if (m_meshFs.IsValid()) {
            (void)m_device->DestroyShaderModule(m_meshFs);
        }
        if (m_meshVs.IsValid()) {
            (void)m_device->DestroyShaderModule(m_meshVs);
        }
        if (m_quadFs.IsValid()) {
            (void)m_device->DestroyShaderModule(m_quadFs);
        }
        if (m_quadVs.IsValid()) {
            (void)m_device->DestroyShaderModule(m_quadVs);
        }
        if (m_meshPipeLayout.IsValid()) {
            (void)m_device->DestroyPipelineLayout(m_meshPipeLayout);
        }
        if (m_quadPipeLayout.IsValid()) {
            (void)m_device->DestroyPipelineLayout(m_quadPipeLayout);
        }
        if (m_viewportBgl.IsValid()) {
            (void)m_device->DestroyBindGroupLayout(m_viewportBgl);
        }
        if (m_meshTexBgl.IsValid()) {
            (void)m_device->DestroyBindGroupLayout(m_meshTexBgl);
        }
        if (m_quadTexBgl.IsValid()) {
            (void)m_device->DestroyBindGroupLayout(m_quadTexBgl);
        }
        if (m_nearestSampler.IsValid()) {
            (void)m_device->DestroySampler(m_nearestSampler);
        }
        DestroyOffscreenTarget();
        auto destroyTex = [&](rhi::TextureViewHandle& tv, rhi::TextureHandle& tex) {
            if (tv.IsValid()) {
                (void)m_device->DestroyTextureView(tv);
            }
            if (tex.IsValid()) {
                (void)m_device->DestroyTexture(tex);
            }
        };
        destroyTex(m_trailView, m_trailTex);
        destroyTex(m_particleView, m_particleTex);
        destroyTex(m_whiteView, m_whiteTex);

        (void)m_device->WaitIdle();
        m_device->CollectGarbage();
    }

    m_meshPremulPipeline = rhi::RenderPipelineHandle{};
    m_meshAlphaPipeline = rhi::RenderPipelineHandle{};
    m_quadPremulPipeline = rhi::RenderPipelineHandle{};
    m_quadAlphaPipeline = rhi::RenderPipelineHandle{};
    m_meshFs = rhi::ShaderModuleHandle{};
    m_meshVs = rhi::ShaderModuleHandle{};
    m_quadFs = rhi::ShaderModuleHandle{};
    m_quadVs = rhi::ShaderModuleHandle{};
    m_meshPipeLayout = rhi::PipelineLayoutHandle{};
    m_quadPipeLayout = rhi::PipelineLayoutHandle{};
    m_viewportBgl = rhi::BindGroupLayoutHandle{};
    m_meshTexBgl = rhi::BindGroupLayoutHandle{};
    m_quadTexBgl = rhi::BindGroupLayoutHandle{};
    m_nearestSampler = rhi::SamplerHandle{};
    m_colorView = rhi::TextureViewHandle{};
    m_colorTex = rhi::TextureHandle{};
    m_trailView = rhi::TextureViewHandle{};
    m_trailTex = rhi::TextureHandle{};
    m_particleView = rhi::TextureViewHandle{};
    m_particleTex = rhi::TextureHandle{};
    m_spriteAtlasView = rhi::TextureViewHandle{};
    m_spriteAtlasTex = rhi::TextureHandle{};
    m_whiteView = rhi::TextureViewHandle{};
    m_whiteTex = rhi::TextureHandle{};
}

Result<void> Renderer2D::Initialize(const Renderer2DConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid() || config.device == nullptr || config.width == 0u || config.height == 0u) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidArgument, "invalid Renderer2DConfig", 1u));
    }
    if (config.device->IsLost()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::DeviceLost, "device is already lost", 2u));
    }

    m_allocator = config.allocator;
    void* mem = m_allocator.allocate(m_allocator.state, sizeof(Renderer2DImpl), alignof(Renderer2DImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "Renderer2DImpl alloc failed", 3u));
    }
    m_impl = new (mem) Renderer2DImpl(m_allocator);
    m_impl->sessionId = config.sessionId != 0u ? config.sessionId : 1u;
    m_impl->clockContext = config.clockContext;
    m_impl->clockNowNs = config.clockNowNs;
    const StringView effectiveBuild = !config.buildId.IsEmpty() ? config.buildId : StringView("runtime2d-default");
    if (!m_impl->buildId.TryAssign(effectiveBuild)) {
        Shutdown();
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "buildId copy failed", 4u));
    }

    m_device = config.device;
    m_readbackProvider = config.readbackProvider;
    m_width = config.width;
    m_height = config.height;
    m_maxTextureSlots = (config.maxTextureSlots >= 1u && config.maxTextureSlots <= 4u) ? config.maxTextureSlots : 4u;
    m_colorFormat = config.colorFormat;
    m_createOffscreenTarget = config.createOffscreenTarget;
    m_frameCursor = 0u;
    m_waitIdleCalls = 0u;
    m_readbackCount = 0u;
    m_readbackPending = false;
    m_deviceLost = false;
    m_externalSpriteLoaded = false;
    m_spriteAtlasWidth = 96u;
    m_spriteAtlasHeight = 96u;
    m_deviceGeneration = 0u;
    m_cachedExternalSpriteRgba = Array<uint8_t>(m_allocator);

    Result<void> step = CreateDeviceResources();
    if (step.IsErr()) {
        Shutdown();
        return step;
    }
    m_initialized = true;
    return Result<void>::Success();
}

void Renderer2D::ReleaseExternalTextureViews() noexcept {
    if (m_impl == nullptr || m_impl->externalViewCount == 0u) {
        return;
    }
    const bool live = m_device != nullptr && !m_device->IsLost();
    for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
        if (live && m_impl->externalViews[i].view.IsValid()) {
            (void)m_impl->batchFrames.InvalidateView(m_impl->externalViews[i].view);
            (void)m_device->DestroyTextureView(m_impl->externalViews[i].view);
        }
        m_impl->externalViews[i] = Renderer2DImpl::ExternalViewEntry{};
    }
    m_impl->externalViewCount = 0u;
}

void Renderer2D::OnDeviceLost() noexcept {
    if (!m_initialized) {
        return;
    }
    m_deviceLost = true;
    m_readbackPending = false;
    // C07-01 / C22-04: On device loss, NEVER wait on dead GPU signals; invalidate old caches/pipelines/fences immediately.
    DestroyDeviceResources(m_device != nullptr && !m_device->IsLost());
    m_device = nullptr;
}

Result<void> Renderer2D::RebindDevice(rhi::IDevice* newDevice, IReadbackProvider* readbackProvider) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 30u));
    }
    if (newDevice == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidArgument, "null newDevice for RebindDevice", 31u));
    }
    if (newDevice->IsLost()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::DeviceLost, "replacement device is already lost", 32u));
    }

    if (m_device != nullptr) {
        DestroyDeviceResources(!m_device->IsLost());
        m_device = nullptr;
    }
    if (readbackProvider != nullptr) {
        m_readbackProvider = readbackProvider;
    }

    m_device = newDevice;
    m_frameCursor = 0u;
    m_readbackPending = false;

    Result<void> step = CreateDeviceResources();
    if (step.IsErr()) {
        DestroyDeviceResources(m_device != nullptr && !m_device->IsLost());
        m_device = nullptr;
        m_deviceLost = true;
        return step;
    }
    m_deviceLost = false;
    return Result<void>::Success();
}

void Renderer2D::Shutdown() noexcept {
    DestroyDeviceResources(m_device != nullptr && !m_device->IsLost());
    if (m_impl != nullptr) {
        m_impl->activeSpriteLease = {};
        m_impl->retiredSprites.Reset();
        m_impl->stagedSprite.cachedRgba.Reset();
        m_impl->spriteHydration.Reset();
        m_impl->assetManager.Reset();
        m_impl->activeWarmupManifest.Reset();
        m_impl->pipelineIndex.Reset();
        m_impl->pipelineKeyStrings.Reset();
        m_impl->pipelineLookups.Reset();
        m_impl->cachedWarmupManifestJson.Release();
        m_impl->cachedWarmupBundleBytes.Reset();
        m_impl->~Renderer2DImpl();
        if (m_allocator.IsValid()) {
            m_allocator.deallocate(m_allocator.state, m_impl, sizeof(Renderer2DImpl), alignof(Renderer2DImpl));
        }
        m_impl = nullptr;
    }
    m_cachedExternalSpriteRgba.Reset();
    m_device = nullptr;
    m_readbackProvider = nullptr;
    m_width = 0u;
    m_height = 0u;
    m_initialized = false;
    m_deviceLost = false;
    m_readbackPending = false;
    m_externalSpriteLoaded = false;
    m_spriteAtlasWidth = 0u;
    m_spriteAtlasHeight = 0u;
    m_deviceGeneration = 0u;
    m_visibilityCount = 0u;
    m_jobVisibleSprites = 0u;
    m_jobCulledSprites = 0u;
    m_visibilityHash = 0u;
    m_hasJobVisibility = false;
}

uint64_t Renderer2D::TrackedGpuResourceBytes() const noexcept {
    if (!m_initialized || m_deviceLost) {
        return 0u;
    }
    uint64_t bytes = 0u;
    // Sampled textures: white (4x4), particle (32x32), trail (16x16), active sprite atlas (WxH).
    bytes += 4u * 4u * 4u;
    bytes += 32u * 32u * 4u;
    bytes += 16u * 16u * 4u;
    bytes += static_cast<uint64_t>(m_spriteAtlasWidth) * static_cast<uint64_t>(m_spriteAtlasHeight) * 4u;
    // Offscreen color target (if created).
    if (m_createOffscreenTarget && m_colorTex.IsValid()) {
        bytes += static_cast<uint64_t>(m_width) * static_cast<uint64_t>(m_height) * 4u;
    }
    // Triple-buffered GPU ring buffers + viewport UBOs.
    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        bytes += static_cast<uint64_t>(m_slots[s].instanceCapBytes);
        bytes += static_cast<uint64_t>(m_slots[s].meshVertCapBytes);
        bytes += static_cast<uint64_t>(m_slots[s].meshIdx16CapBytes);
        bytes += static_cast<uint64_t>(m_slots[s].meshIdx32CapBytes);
        if (m_slots[s].viewportUbo.IsValid()) {
            bytes += sizeof(ViewportUboData);
        }
    }
    return bytes;
}

void Renderer2D::AcquireSpriteReaderLease() noexcept {
    if (m_impl != nullptr) {
        ++m_impl->spriteActiveReaders;
    }
}

void Renderer2D::ReleaseSpriteReaderLease() noexcept {
    if (m_impl != nullptr && m_impl->spriteActiveReaders > 0u) {
        --m_impl->spriteActiveReaders;
        if (m_impl->spriteActiveReaders == 0u) {
            ReclaimRetiredTextures();
        }
    }
}

void Renderer2D::ReclaimRetiredTextures() noexcept {
    if (m_impl == nullptr || m_device == nullptr || m_deviceLost || m_device->IsLost()) {
        return;
    }
    m_device->Poll();
    if (m_impl->spriteActiveReaders > 0u) {
        return;
    }
    size_t writeIdx = 0u;
    const uint32_t curEpoch = m_device->GetEpoch();
    for (size_t i = 0u; i < m_impl->retiredSprites.Size(); ++i) {
        Renderer2DImpl::RetiredSpriteEntry& e = m_impl->retiredSprites.Data()[i];
        const bool fenceDone = !e.fenceToken.IsValid() || e.fenceToken.epoch != curEpoch || m_device->IsComplete(e.fenceToken);
        if (!fenceDone) {
            if (writeIdx != i) {
                m_impl->retiredSprites.Data()[writeIdx] = std::move(e);
            }
            ++writeIdx;
            continue;
        }
        if (e.deviceEpoch == curEpoch) {
            if (e.view.IsValid()) {
                (void)m_impl->batchFrames.InvalidateView(e.view);
                (void)m_device->DestroyTextureView(e.view);
            }
            if (e.texture.IsValid() && m_device->GetTextureDesc(e.texture).IsOk()) {
                (void)m_device->DestroyTexture(e.texture);
            }
        }
        e.texture = rhi::TextureHandle{};
        e.view = rhi::TextureViewHandle{};
        e.lease = {};
        ++m_impl->spriteReclaimedRetired;
    }
    while (m_impl->retiredSprites.Size() > writeIdx) {
        m_impl->retiredSprites.PopBack();
    }
    if (m_impl->assetManager) {
        (void)m_impl->assetManager->Reclaim(0u);
    }
}

AssetTextureStateInfo Renderer2D::AssetTextureState() const noexcept {
    AssetTextureStateInfo info{};
    if (m_impl == nullptr) {
        return info;
    }
    info.sourceKind = m_impl->spriteSourceKind;
    const asset::LoadTicket active = m_impl->activeSpriteLease.Ticket();
    info.publishedVersion = active.version;
    info.leaseSequence = active.sequence;
    info.activeReaderCount = m_impl->spriteActiveReaders;
    info.pendingRetiredTextures = static_cast<uint32_t>(m_impl->retiredSprites.Size());
    info.reclaimedRetiredTextures = m_impl->spriteReclaimedRetired;
    info.rejectedStaleUploads = m_impl->spriteRejectedStale;
    info.rejectedCookedBundles = m_impl->spriteRejectedCooked;
    info.cookedClosureVerifiedCount = m_impl->spriteCookedClosureCount;
    if (m_impl->spriteHydration) {
        const asset::HydrationStats hs = m_impl->spriteHydration->Stats();
        info.hydratedGpuBytes = hs.currentGpuBytes;
        info.peakHydratedGpuBytes = hs.peakGpuBytes;
    }
    return info;
}

Result<StagedSpriteUploadTicket> Renderer2D::StageExternalSpriteUploadRGBA8(
    uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels) noexcept {
    if (!m_initialized || m_impl == nullptr || !m_impl->assetManager || !m_impl->spriteHydration) {
        return Result<StagedSpriteUploadTicket>::Failure(
            MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 20u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<StagedSpriteUploadTicket>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 20u));
    }
    Result<Array<uint8_t>> packed = PackNrg1Texture(m_allocator, width, height, rgbaPixels);
    if (packed.IsErr()) {
        return packed.GetError();
    }
    Array<uint8_t> cachedCopy(m_allocator);
    if (!cachedCopy.Reserve(rgbaPixels.Size())) {
        return Result<StagedSpriteUploadTicket>::Failure(
            MakeRendererError(ErrorCode::OutOfMemory, "sprite cache alloc failed", 22u));
    }
    for (size_t i = 0u; i < rgbaPixels.Size(); ++i) {
        (void)cachedCopy.TryPushBack(rgbaPixels.Data()[i]);
    }

    Result<asset::UploadTicket> up = BeginSpriteUpload(*m_impl, packed.Value().AsSpan());
    if (up.IsErr()) {
        return up.GetError();
    }

    m_impl->stagedSprite.active = true;
    m_impl->stagedSprite.width = width;
    m_impl->stagedSprite.height = height;
    m_impl->stagedSprite.uploadTicket = up.Value();
    m_impl->stagedSprite.cachedRgba = std::move(cachedCopy);

    return Result<StagedSpriteUploadTicket>::Success(
        StagedSpriteUploadTicket{up.Value().cpu.version, up.Value().cpu.sequence, up.Value().gpu});
}

Result<void> Renderer2D::FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept {
    if (!m_initialized || m_impl == nullptr || !m_impl->assetManager || !m_impl->spriteHydration) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 20u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 20u));
    }
    // C12-01 counterexample: stale/superseded upload ticket MUST NEVER overwrite a newer published texture!
    if (!ticket.IsValid() || !m_impl->stagedSprite.active ||
        ticket.version <= m_impl->activeSpriteLease.Ticket().version ||
        ticket.version != m_impl->stagedSprite.uploadTicket.cpu.version ||
        ticket.cpuSequence != m_impl->stagedSprite.uploadTicket.cpu.sequence ||
        ticket.gpuToken != m_impl->stagedSprite.uploadTicket.gpu) {
        ++m_impl->spriteRejectedStale;
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::StaleLease, "stale or superseded sprite upload ticket rejected", 28u));
    }

    // Reserve retirement storage before committing. A live reader or GPU fence may
    // still require the old view and lease, even when the allocator is exhausted.
    const size_t need = m_impl->retiredSprites.Size() + 1u;
    if ((m_impl->retiredSprites.Capacity() < need && !m_impl->retiredSprites.Reserve(need < 8u ? 8u : need * 2u)) ||
        !m_impl->retiredSprites.TryEmplaceBack()) {
        return MakeRendererError(ErrorCode::OutOfMemory, "sprite retirement allocation failed", 28u);
    }
    m_device->Poll();
    rhi::TextureHandle newTex{};
    rhi::TextureViewHandle newView{};
    asset::ReadLease newLease{};
    Result<void> fin =
        FinishSpriteUpload(*m_impl, *m_device, m_impl->stagedSprite.uploadTicket, newTex, newView, newLease);
    if (fin.IsErr()) {
        m_impl->retiredSprites.PopBack();
        if (fin.Code() == ErrorCode::StaleLease) {
            ++m_impl->spriteRejectedStale;
        }
        return fin;
    }

    Renderer2DImpl::RetiredSpriteEntry& ret = m_impl->retiredSprites.Data()[need - 1u];
    ret.texture = m_spriteAtlasTex;
    ret.view = m_spriteAtlasView;
    ret.lease = std::move(m_impl->activeSpriteLease);
    ret.fenceToken = m_impl->lastSubmittedFrameToken;
    ret.deviceEpoch = m_device->GetEpoch();

    m_spriteAtlasTex = newTex;
    m_spriteAtlasView = newView;
    m_spriteAtlasWidth = m_impl->stagedSprite.width;
    m_spriteAtlasHeight = m_impl->stagedSprite.height;
    m_externalSpriteLoaded = true;
    m_cachedExternalSpriteRgba = std::move(m_impl->stagedSprite.cachedRgba);

    m_impl->spriteSourceKind = SpriteAssetSourceKind::DirectRgba8;
    m_impl->activeSpriteLease = std::move(newLease);
    m_impl->stagedSprite.active = false;
    ++m_impl->spriteViewGen;
    ++m_impl->graphResourceVersion;
    ReclaimRetiredTextures();
    return Result<void>::Success();
}

Result<void> Renderer2D::LoadExternalSpriteTextureRGBA8(uint32_t width, uint32_t height,
                                                        Span<const uint8_t> rgbaPixels) noexcept {
    Result<StagedSpriteUploadTicket> staged = StageExternalSpriteUploadRGBA8(width, height, rgbaPixels);
    if (staged.IsErr()) {
        return staged.GetError();
    }
    Result<void> step = WaitForSpriteUpload(*m_device, staged.Value().gpuToken);
    if (step.IsOk()) {
        step = FinishStagedSpriteUpload(staged.Value());
    }
    if (step.IsErr()) {
        // The synchronous caller never receives a ticket to finish later.
        m_impl->stagedSprite.active = false;
        m_impl->stagedSprite.cachedRgba.Reset();
    }
    return step;
}

Result<void> Renderer2D::LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t> pngBytes) noexcept {
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 23u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 23u));
    }
    if (pngBytes.IsEmpty() || pngBytes.Data() == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidArgument, "empty PNG buffer", 24u));
    }
    Result<detail::DecodedImageRGBA8> decoded = detail::DecodePngRGBA8(m_allocator, pngBytes);
    if (decoded.IsErr()) {
        return decoded.GetError();
    }
    Result<void> r =
        LoadExternalSpriteTextureRGBA8(decoded.Value().width, decoded.Value().height, decoded.Value().rgba.AsSpan());
    if (r.IsOk()) {
        m_impl->spriteSourceKind = SpriteAssetSourceKind::DirectPng;
    }
    return r;
}

Result<void> Renderer2D::LoadExternalSpriteTexture(const char* pngPath) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 25u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 25u));
    }
    if (pngPath == nullptr || pngPath[0] == '\0') {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidArgument, "empty PNG path", 26u));
    }
    Result<Array<uint8_t>> fileBytes = detail::ReadBinaryFile(m_allocator, pngPath);
    if (fileBytes.IsErr()) {
        return fileBytes.GetError();
    }
    return LoadExternalSpriteTextureFromPngBytes(fileBytes.Value().AsSpan());
}

Result<void> Renderer2D::LoadCookedSpriteBundle(StringView manifestJson, uint64_t rootGuid,
                                                Span<const CookedArtifactBlob> blobs) noexcept {
    if (!m_initialized || m_impl == nullptr || !m_impl->assetManager || !m_impl->spriteHydration) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 27u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 27u));
    }
    auto rejectCooked = [&](Error err) noexcept -> Result<void> {
        ++m_impl->spriteRejectedCooked;
        return Result<void>::Failure(err);
    };
    if (manifestJson.IsEmpty() || rootGuid == 0u || blobs.IsEmpty()) {
        return rejectCooked(MakeRendererError(ErrorCode::InvalidArgument, "invalid cooked bundle inputs", 27u));
    }

    // 1. Parse canonical cooked manifest (C12 CookedBundle). Never silently fall back to bare PNG!
    Result<asset::cook::CookedBundle> bundleRes = asset::cook::CookedBundle::Parse(m_allocator, manifestJson);
    if (bundleRes.IsErr()) {
        return rejectCooked(bundleRes.GetError());
    }
    const asset::cook::CookedBundle& bundle = bundleRes.Value();

    // 2. Compute transitive dependency closure in dependency-first order (rejects missing dependencies / cycles).
    const uint64_t roots[1] = {rootGuid};
    Result<Array<uint32_t>> closureRes =
        bundle.CollectClosure(m_allocator, Span<const uint64_t>(roots, 1u), 256u);
    if (closureRes.IsErr()) {
        return rejectCooked(closureRes.GetError());
    }
    const Array<uint32_t>& closure = closureRes.Value();

    auto findBlob = [&](uint64_t guid) noexcept -> const CookedArtifactBlob* {
        for (size_t i = 0u; i < blobs.Size(); ++i) {
            if (blobs.Data()[i].guid == guid) {
                return &blobs.Data()[i];
            }
        }
        return nullptr;
    };

    // 3. Verify EVERY dependency and root artifact SHA-256, size, header, and format before publishing!
    for (size_t i = 0u; i < closure.Size(); ++i) {
        const asset::cook::Entry& entry = bundle.Entries()[closure.Data()[i]];
        const CookedArtifactBlob* blob = findBlob(entry.guid);
        if (blob == nullptr || blob->bytes.Data() == nullptr) {
            return rejectCooked(MakeRendererError(ErrorCode::MissingDependency,
                                                  "cooked bundle missing artifact blob for dependency closure",
                                                  static_cast<uint32_t>(i)));
        }
        Result<void> verified = bundle.Verify(entry.guid, blob->bytes);
        if (verified.IsErr()) {
            return rejectCooked(verified.GetError());
        }
    }

    // 4. Extract root Texture ("NRG1") or Atlas ("NAT1") payload and publish through unified AssetManager + Hydration!
    const asset::cook::Entry* rootEntry = bundle.Find(rootGuid);
    const CookedArtifactBlob* rootBlob = findBlob(rootGuid);
    if (rootEntry == nullptr || rootBlob == nullptr) {
        return rejectCooked(MakeRendererError(ErrorCode::NotFound, "cooked root guid not found", 27u));
    }

    uint32_t w = 0u;
    uint32_t h = 0u;
    Span<const uint8_t> rgbaPixels{};
    if (rootEntry->kind == asset::cook::Kind::Texture) {
        const Span<const uint8_t> raw = rootBlob->bytes;
        w = static_cast<uint32_t>(raw[4]) + 256u * static_cast<uint32_t>(raw[5]);
        h = static_cast<uint32_t>(raw[6]) + 256u * static_cast<uint32_t>(raw[7]);
        rgbaPixels = raw.Subspan(8u, raw.Size() - 8u);
    } else if (rootEntry->kind == asset::cook::Kind::Atlas) {
        Result<asset::cook::AtlasView> av = asset::cook::AtlasView::Parse(rootBlob->bytes);
        if (av.IsErr()) {
            return rejectCooked(av.GetError());
        }
        w = av.Value().Width();
        h = av.Value().Height();
        rgbaPixels = av.Value().Pixels();
    } else {
        return rejectCooked(
            MakeRendererError(ErrorCode::IncompatibleContent, "cooked root artifact must be Texture or Atlas", 27u));
    }

    Result<void> published = LoadExternalSpriteTextureRGBA8(w, h, rgbaPixels);
    if (published.IsErr()) {
        return rejectCooked(published.GetError());
    }
    m_impl->spriteSourceKind = SpriteAssetSourceKind::CookedBundle;
    m_impl->spriteCookedClosureCount = static_cast<uint32_t>(closure.Size());
    return Result<void>::Success();
}

Result<void> Renderer2D::LoadShaderWarmupManifest(StringView manifestJson, Span<const StringView> requiredVariantKeys,
                                                  Span<const uint8_t> projectBundleBytes,
                                                  bool rejectStaleDiskCache) noexcept {
    if (!m_initialized || m_impl == nullptr || !m_impl->shaderLibrary) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 50u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 50u));
    }

    shader::WarmupManifest candidate;
    Result<void> loaded = candidate.LoadFromJson(m_allocator, manifestJson);
    if (loaded.IsErr()) {
        return loaded;
    }

    // 1. Validate disk cache identity against live runtime (backend, driver, engineCacheVersion, buildId).
    const shader::DiskCacheIdentity runtimeId = MakeRuntimeDiskCacheIdentity(*m_impl, *m_device);

    const bool cacheCompatible = candidate.Header().MatchesRuntime(runtimeId);
    if (!cacheCompatible) {
        ++m_impl->warmupStats.staleCacheRejections;
        m_impl->warmupStats.diskCacheCompatible = false;
        m_impl->warmupStats.diskCacheResetRequired = true;
        m_impl->shaderLibrary->ClearModuleCache();
        if (rejectStaleDiskCache) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::VersionMismatch, "stale shader warmup disk cache rejected", 51u));
        }
    }

    // 2. Independently verify every required project variant key (empty manifest NEVER satisfies required keys,
    //    and built-in 4 pipelines remain accounted separately).
    if (!requiredVariantKeys.IsEmpty()) {
        Result<void> reqCheck = candidate.Require(requiredVariantKeys, shader::WarmupTier::Bootstrap);
        if (reqCheck.IsErr()) {
            ++m_impl->warmupStats.missingRequiredRejections;
            return reqCheck;
        }
    }

    // 3. Optionally mount and warm project NVSH bundle against the candidate manifest.
    shader::WarmupReport wr{};
    wr.diskCacheCompatible = cacheCompatible;
    wr.diskCacheResetRequired = !cacheCompatible;
    wr.totalEntries = static_cast<uint32_t>(candidate.EntryCount());
    if (!projectBundleBytes.IsEmpty()) {
        Result<shader::MountReport> mounted = m_impl->shaderLibrary->MountProjectBundle(projectBundleBytes, candidate);
        if (mounted.IsErr()) {
            return mounted.GetError();
        }
        Result<shader::WarmupReport> warmed =
            m_impl->shaderLibrary->WarmupFromManifest(candidate, shader::WarmupTier::Optional, &wr);
        if (warmed.IsErr()) {
            return warmed.GetError();
        }
    }

    // 4. Commit manifest & rebuild O(log P) WarmupPipelineIndex at current device epoch.
    String jsonCopy(m_allocator);
    if (!jsonCopy.TryAssign(manifestJson)) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "manifest json copy failed", 52u));
    }
    Array<uint8_t> bundleCopy(m_allocator);
    if (!projectBundleBytes.IsEmpty()) {
        if (!bundleCopy.Reserve(projectBundleBytes.Size())) {
            return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "bundle copy failed", 53u));
        }
        for (size_t i = 0u; i < projectBundleBytes.Size(); ++i) {
            (void)bundleCopy.TryPushBack(projectBundleBytes.Data()[i]);
        }
    }

    m_impl->activeWarmupManifest = std::move(candidate);
    m_impl->cachedWarmupManifestJson = std::move(jsonCopy);
    m_impl->cachedWarmupBundleBytes = std::move(bundleCopy);

    Result<void> idxRes = RebuildPipelineIndexInternal(*m_impl, m_device->GetEpoch());
    if (idxRes.IsErr()) {
        return idxRes;
    }

    m_impl->warmupStats.projectManifestLoaded = true;
    m_impl->warmupStats.diskCacheCompatible = wr.diskCacheCompatible;
    m_impl->warmupStats.diskCacheResetRequired = wr.diskCacheResetRequired;
    m_impl->warmupStats.projectEntriesTotal = wr.totalEntries;
    m_impl->warmupStats.projectEntriesWarmed = wr.succeeded;
    return Result<void>::Success();
}

ShaderWarmupStats Renderer2D::LastShaderWarmupStats() const noexcept {
    if (m_impl == nullptr) {
        return ShaderWarmupStats{};
    }
    return m_impl->warmupStats;
}

void Renderer2D::SetRenderGraphFaultMode(RenderGraphFaultMode mode) noexcept {
    if (m_impl != nullptr) {
        m_impl->faultMode = mode;
        if (m_impl->renderPipeline.IsInitialized()) {
            m_impl->renderPipeline.InvalidatePlanCache();
        }
    }
}

RenderGraphFaultMode Renderer2D::GetRenderGraphFaultMode() const noexcept {
    return m_impl != nullptr ? m_impl->faultMode : RenderGraphFaultMode::None;
}

RenderGraphTelemetry Renderer2D::LastRenderGraphTelemetry() const noexcept {
    if (m_impl == nullptr) {
        return RenderGraphTelemetry{};
    }
    return m_impl->lastTelemetry;
}

bool Renderer2D::IsBufferValidInTracker(rhi::BufferHandle buffer) const noexcept {
    if (m_impl == nullptr || m_device == nullptr || m_deviceLost || !buffer.IsValid()) {
        return false;
    }
    const Result<rhi::NormalizedBufferDesc> bd = m_device->GetBufferDesc(buffer);
    if (bd.IsErr()) {
        return false;
    }
    const Result<bool> valid =
        m_impl->renderPipeline.StateTracker().IsBufferRangeValid(buffer.value, 0u, bd.Value().size, false);
    return valid.IsOk() && valid.Value();
}

Result<void> Renderer2D::Resize(uint32_t width, uint32_t height) noexcept {
    if (!m_initialized || width == 0u || height == 0u) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidArgument, "invalid Resize arguments", 2u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before Resize", 2u));
    }
    const uint32_t maxDim = m_device->GetCaps().limits.maxTextureDimension2D;
    if (maxDim > 0u && (width > maxDim || height > maxDim)) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::OutOfCapacity, "Resize dimensions exceed maxTextureDimension2D", 19u));
    }
    if (width == m_width && height == m_height &&
        (!m_createOffscreenTarget || (m_colorTex.IsValid() && m_colorView.IsValid()))) {
        return Result<void>::Success();
    }
    if (m_createOffscreenTarget) {
        // P1-01: Atomic offscreen rebuild — create replacement target BEFORE touching or destroying live target.
        rhi::TextureHandle nextTex{};
        rhi::TextureViewHandle nextView{};
        Result<void> step = CreateOffscreenTargetHandles(width, height, nextTex, nextView);
        if (step.IsErr()) {
            return step;
        }
        (void)m_device->WaitIdle();
        ++m_waitIdleCalls;
        DestroyOffscreenTarget();
        m_colorTex = nextTex;
        m_colorView = nextView;
    }
    m_width = width;
    m_height = height;
    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        m_slots[s].uboDirty = true;
    }
    if (m_impl != nullptr) {
        (void)m_impl->viewport.SetReferenceExtent(m_width, m_height);
        (void)m_impl->viewport.SetRect(0, 0, m_width, m_height);
        (void)m_impl->viewport.SetTargetExtent(rhi::Extent2D{m_width, m_height});
        ++m_impl->graphResourceVersion;
    }
    return Result<void>::Success();
}

void Renderer2D::ApplyJobVisibilityResults(Span<const ActorVisibilityResult> results,
                                           uint64_t visibilityHash) noexcept {
    const uint32_t count = results.Size() <= kMaxActors ? static_cast<uint32_t>(results.Size()) : kMaxActors;
    m_visibilityCount = count;
    m_jobVisibleSprites = 0u;
    m_jobCulledSprites = 0u;
    m_visibilityHash = visibilityHash;
    for (uint32_t i = 0u; i < count; ++i) {
        m_visibilityResults[i] = results.Data()[i];
        if (m_visibilityResults[i].active) {
            if (m_visibilityResults[i].visible) {
                ++m_jobVisibleSprites;
            } else {
                ++m_jobCulledSprites;
            }
        }
    }
    m_hasJobVisibility = true;
}

uint32_t Renderer2D::FilterVisibleBindings(Span<const render::SceneSpriteBinding> candidates,
                                           Span<const uint32_t> candidateActorIndices,
                                           Span<render::SceneSpriteBinding> outVisible) noexcept {
    uint32_t outCount = 0u;
    uint32_t visibleCount = 0u;
    uint32_t culledCount = 0u;
    const size_t n = candidates.Size();
    for (size_t i = 0u; i < n; ++i) {
        bool isVisible = candidates.Data()[i].visual.visible;
        if (isVisible && m_hasJobVisibility && i < candidateActorIndices.Size()) {
            const uint32_t actorIdx = candidateActorIndices.Data()[i];
            if (actorIdx < m_visibilityCount && m_visibilityResults[actorIdx].active) {
                isVisible = m_visibilityResults[actorIdx].visible;
            }
        }
        if (isVisible) {
            ++visibleCount;
            if (outCount < outVisible.Size()) {
                outVisible.Data()[outCount++] = candidates.Data()[i];
            }
        } else {
            ++culledCount;
        }
    }
    if (m_hasJobVisibility) {
        m_jobVisibleSprites = visibleCount;
        m_jobCulledSprites = culledCount;
    }
    return outCount;
}

void Renderer2D::ConfigureGraphics(render::Graphics2D& graphics) const noexcept {
    graphics.SetDefaultPipelines(m_quadAlphaPipeline, m_meshAlphaPipeline);
    graphics.SetDefaultSampler(m_nearestSampler);
    graphics.SetWhiteTexture(m_whiteTex);
}

Result<rhi::TextureViewHandle> Renderer2D::ResolveViewForFrame(rhi::TextureHandle texture,
                                                               Array<TransientViewEntry>& transientViews) noexcept {
    (void)transientViews;
    if (!texture.IsValid() || texture == m_whiteTex) {
        return Result<rhi::TextureViewHandle>::Success(m_whiteView);
    }
    if (texture == m_spriteAtlasTex) {
        return Result<rhi::TextureViewHandle>::Success(m_spriteAtlasView);
    }
    if (texture == m_particleTex) {
        return Result<rhi::TextureViewHandle>::Success(m_particleView);
    }
    if (texture == m_trailTex) {
        return Result<rhi::TextureViewHandle>::Success(m_trailView);
    }
    if (m_impl != nullptr) {
        for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
            if (m_impl->externalViews[i].texture == texture) {
                return Result<rhi::TextureViewHandle>::Success(m_impl->externalViews[i].view);
            }
        }
        rhi::TextureViewDesc tvd{};
        tvd.label = StringView("Runtime2D.ExternalView");
        Result<rhi::TextureViewHandle> created = m_device->CreateTextureView(texture, tvd);
        if (created.IsErr()) {
            return created.GetError();
        }
        if (m_impl->externalViewCount < kMaxExternalViewCache) {
            Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[m_impl->externalViewCount++];
            e.texture = texture;
            e.view = created.Value();
            e.generation = ++m_impl->nextExternalViewGen;
            return Result<rhi::TextureViewHandle>::Success(e.view);
        }
        // Cache full: evict oldest entry safely if between frames (unlikely with 32 slots).
        (void)m_device->DestroyTextureView(created.Value());
        return Result<rhi::TextureViewHandle>::Failure(
            MakeRendererError(ErrorCode::OutOfCapacity, "external view cache full", 3u));
    }
    return Result<rhi::TextureViewHandle>::Failure(MakeRendererError(ErrorCode::InvalidState, "impl missing", 3u));
}

Result<void> Renderer2D::RenderFrame(const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                     rhi::ColorF clearColor, RenderFrameStats* outStats,
                                     rhi::TextureViewHandle overrideColorView) noexcept {
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 4u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before RenderFrame", 4u));
    }
    const rhi::TextureViewHandle targetView = overrideColorView.IsValid() ? overrideColorView : m_colorView;
    if (!targetView.IsValid()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "no color target view", 5u));
    }
    const Result<rhi::TextureHandle> targetTexRes = m_device->GetTextureViewTexture(targetView);
    if (targetTexRes.IsErr()) {
        return targetTexRes.GetError();
    }
    const rhi::TextureHandle targetTex = targetTexRes.Value();

    // C07-01: Per-frame asynchronous fence polling and deferred reclamation (ZERO WaitIdle!).
    m_device->Poll();
    ReclaimRetiredTextures();

    // Sweep stale external texture views (e.g., retired UI glyph pages) BEFORE BatchFrames2D::BeginFrame.
    {
        uint32_t kept = 0u;
        for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
            const Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[i];
            if (m_device->GetTextureDesc(e.texture).IsOk()) {
                if (kept != i) {
                    m_impl->externalViews[kept] = e;
                }
                ++kept;
            } else {
                (void)m_impl->batchFrames.InvalidateView(e.view);
                (void)m_device->DestroyTextureView(e.view);
            }
        }
        for (uint32_t i = kept; i < m_impl->externalViewCount; ++i) {
            m_impl->externalViews[i] = Renderer2DImpl::ExternalViewEntry{};
        }
        m_impl->externalViewCount = kept;
    }

    const uint64_t encodeStartNs = m_impl->SampleClockNs();

    // Step 1: Compile painter-ordered Batcher2D batches.
    render::BatcherConfig bcfg{};
    bcfg.maxTextureSlots = m_maxTextureSlots;
    bcfg.uploadChunkBytes = 2u * 1024u * 1024u;
    Result<void> step = batcher.Compile(graphics, bcfg);
    if (step.IsErr()) {
        return step;
    }

    const Span<const render::DrawBatch2D> batches = batcher.Batches();

    // Step 2: Acquire a free C10 triple-buffered frame slot (NEVER overwrites an in-flight slot!).
    const size_t batchCap = batches.Size() > 0u ? batches.Size() : 1u;
    const size_t viewCap = 8u + static_cast<size_t>(kMaxExternalViewCache);
    Result<uint32_t> slotRes = m_impl->batchFrames.BeginFrame(batchCap, viewCap);
    if (slotRes.IsErr()) {
        const render::BatchFrameStats2D bfs = m_impl->batchFrames.Stats();
        // Nothing was submitted. StageRender must release UI pins without
        // attributing the previous frame's successful prefix to this attempt.
        RenderGraphTelemetry& tel = m_impl->lastTelemetry;
        tel.busyFrameRejections = bfs.busyFrames;
        tel.lastTotalSegments = 0u;
        tel.lastSucceededSegments = 0u;
        tel.lastFailedSegmentIndex = UINT32_MAX;
        tel.lastAllSegmentsSucceeded = false;
        tel.lastPresented = false;
        tel.lastPartialExecutionSuspected = false;
        tel.lastValidPrefixToken = {};
        tel.lastFailureCode = static_cast<uint32_t>(slotRes.Code());
        tel.lastFailedPassOrdinal = 0u;
        tel.renderGraphCompileNs = 0u;
        tel.encodeDurationNs = 0u;
        tel.presentDurationNs = 0u;
        if (outStats != nullptr) {
            *outStats = RenderFrameStats{};
            outStats->waitIdleCalls = m_waitIdleCalls;
            outStats->readbackCount = m_readbackCount;
        }
        Error error = slotRes.GetError();
        if (error.code == ErrorCode::OutOfCapacity) {
            error.sourceTag = StringView(detail::kFrameSlotBackpressureSource);
        }
        return error;
    }
    const uint32_t curEpochForSlot = m_device->GetEpoch();
    uint32_t slotIdx = slotRes.Value() % kFrameSlots;
    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        const rhi::SubmissionToken tok = m_slots[s].inFlightToken;
        if (!tok.IsValid() || tok.epoch != curEpochForSlot || m_device->IsComplete(tok)) {
            slotIdx = s;
            break;
        }
    }
    FrameBuffers& slot = m_slots[slotIdx];
    m_frameCursor = slotIdx + 1u;

    // Step 3: Register core texture views in BatchFrames2D and resolve cached bind groups.
    auto registerCoreViews = [&]() noexcept -> Result<void> {
        Result<void> r = m_impl->batchFrames.RegisterView(m_whiteTex, m_whiteView, 1u);
        if (r.IsOk()) {
            r = m_impl->batchFrames.RegisterView(m_spriteAtlasTex, m_spriteAtlasView, m_impl->spriteViewGen);
        }
        if (r.IsOk()) {
            r = m_impl->batchFrames.RegisterView(m_particleTex, m_particleView, 1u);
        }
        if (r.IsOk()) {
            r = m_impl->batchFrames.RegisterView(m_trailTex, m_trailView, 1u);
        }
        for (uint32_t i = 0u; i < m_impl->externalViewCount && r.IsOk(); ++i) {
            r = m_impl->batchFrames.RegisterView(m_impl->externalViews[i].texture, m_impl->externalViews[i].view,
                                                 m_impl->externalViews[i].generation);
        }
        return r;
    };

    step = registerCoreViews();

    const size_t instBytes = batcher.UploadInstances().Size() * sizeof(render::Instance2D);
    const size_t vertBytes = batcher.MergedVertices().Size() * sizeof(render::Vertex2D);
    const size_t idx16Bytes = batcher.MergedIndices16().Size() * sizeof(uint16_t);
    const size_t idx32Bytes = batcher.MergedIndices32().Size() * sizeof(uint32_t);

    if (step.IsOk() && instBytes > 0u) {
        const rhi::BufferHandle prev = slot.instanceBuf;
        step = EnsureSlotBuffer(slot.instanceBuf, slot.instanceCapBytes, instBytes, rhi::BufferUsage::Vertex,
                                "Runtime2D.Instances");
        if (slot.instanceBuf != prev) {
            slot.instanceValidInTracker = false;
        }
    }
    if (step.IsOk() && vertBytes > 0u) {
        const rhi::BufferHandle prev = slot.meshVertBuf;
        step = EnsureSlotBuffer(slot.meshVertBuf, slot.meshVertCapBytes, vertBytes, rhi::BufferUsage::Vertex,
                                "Runtime2D.MeshVerts");
        if (slot.meshVertBuf != prev) {
            slot.meshVertValidInTracker = false;
        }
    }
    if (step.IsOk() && idx16Bytes > 0u) {
        const rhi::BufferHandle prev = slot.meshIdx16Buf;
        step = EnsureSlotBuffer(slot.meshIdx16Buf, slot.meshIdx16CapBytes, idx16Bytes, rhi::BufferUsage::Index,
                                "Runtime2D.MeshIdx16");
        if (slot.meshIdx16Buf != prev) {
            slot.meshIdx16ValidInTracker = false;
        }
    }
    if (step.IsOk() && idx32Bytes > 0u) {
        const rhi::BufferHandle prev = slot.meshIdx32Buf;
        step = EnsureSlotBuffer(slot.meshIdx32Buf, slot.meshIdx32CapBytes, idx32Bytes, rhi::BufferUsage::Index,
                                "Runtime2D.MeshIdx32");
        if (slot.meshIdx32Buf != prev) {
            slot.meshIdx32ValidInTracker = false;
        }
    }

    RenderFrameStats stats{};
    stats.batchCount = static_cast<uint32_t>(batches.Size());
    stats.jobVisibleSprites = m_jobVisibleSprites;
    stats.jobCulledSprites = m_jobCulledSprites;
    stats.visibilityHash = m_visibilityHash;
    stats.culledSprites = graphics.CulledCount() + m_jobCulledSprites;
    stats.orderHash = batcher.LastOrderHash();

    Array<TransientViewEntry> unusedTransient(m_allocator);
    auto resolveAndRegisterView = [&](rhi::TextureHandle tex) noexcept -> Result<rhi::TextureViewHandle> {
        if (!tex.IsValid() || tex == m_whiteTex) {
            return Result<rhi::TextureViewHandle>::Success(m_whiteView);
        }
        if (tex == m_spriteAtlasTex) {
            return Result<rhi::TextureViewHandle>::Success(m_spriteAtlasView);
        }
        if (tex == m_particleTex) {
            return Result<rhi::TextureViewHandle>::Success(m_particleView);
        }
        if (tex == m_trailTex) {
            return Result<rhi::TextureViewHandle>::Success(m_trailView);
        }
        const uint32_t prevCount = m_impl->externalViewCount;
        Result<rhi::TextureViewHandle> tv = ResolveViewForFrame(tex, unusedTransient);
        if (tv.IsErr()) {
            return tv;
        }
        if (m_impl->externalViewCount > prevCount) {
            const Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[m_impl->externalViewCount - 1u];
            Result<void> reg = m_impl->batchFrames.RegisterView(e.texture, e.view, e.generation);
            if (reg.IsErr()) {
                return reg.GetError();
            }
        }
        return tv;
    };

    const uint32_t curEpoch = m_device->GetEpoch();
    for (size_t bi = 0u; bi < batches.Size() && step.IsOk(); ++bi) {
        const render::DrawBatch2D& b = batches[bi];

        // C08-01: Record live per-frame WarmupPipelineIndex hits for the 4 built-in pipelines.
        const char* builtinName = nullptr;
        if (b.key.pipeline == m_quadAlphaPipeline) {
            builtinName = shader::kRuntime2DBuiltins[0].name;
        } else if (b.key.pipeline == m_quadPremulPipeline) {
            builtinName = shader::kRuntime2DBuiltins[1].name;
        } else if (b.key.pipeline == m_meshAlphaPipeline) {
            builtinName = shader::kRuntime2DBuiltins[2].name;
        } else if (b.key.pipeline == m_meshPremulPipeline) {
            builtinName = shader::kRuntime2DBuiltins[3].name;
        }
        if (builtinName != nullptr) {
            const Result<uint32_t> hit = m_impl->pipelineIndex.Find(MakePipelineLookup(StringView(builtinName)), curEpoch);
            if (hit.IsOk() && hit.Value() < 4u) {
                ++m_impl->warmupStats.pipelineIndexHits;
                ++m_impl->warmupStats.builtinFrameHits[hit.Value()];
            } else {
                ++m_impl->warmupStats.pipelineIndexMisses;
            }
        } else {
            ++m_impl->warmupStats.pipelineIndexMisses;
        }

        rhi::BindGroupHandle texBg{};
        if (b.kind == render::Draw2DKind::InstancedQuad48B) {
            ++stats.instancedDraws;
            rhi::TextureViewHandle views[4] = {m_whiteView, m_whiteView, m_whiteView, m_whiteView};
            for (uint32_t s = 0u; s < b.textureSlotCount && s < 4u; ++s) {
                Result<rhi::TextureViewHandle> tv = resolveAndRegisterView(b.textureSlots[s]);
                if (tv.IsErr()) {
                    step = tv.GetError();
                    break;
                }
                views[s] = tv.Value();
            }
            if (step.IsErr()) {
                break;
            }
            const rhi::SamplerHandle samp = b.key.sampler.IsValid() ? b.key.sampler : m_nearestSampler;
            const rhi::BindGroupEntry entries[8] = {
                {0u, rhi::BindGroupResource::FromTextureView(views[0])},
                {1u, rhi::BindGroupResource::FromTextureView(views[1])},
                {2u, rhi::BindGroupResource::FromTextureView(views[2])},
                {3u, rhi::BindGroupResource::FromTextureView(views[3])},
                {4u, rhi::BindGroupResource::FromSampler(samp)},
                {5u, rhi::BindGroupResource::FromSampler(samp)},
                {6u, rhi::BindGroupResource::FromSampler(samp)},
                {7u, rhi::BindGroupResource::FromSampler(samp)},
            };
            step = TakeHandle(
                m_impl->batchFrames.ResolveGroup({StringView("Runtime2D.QuadBG"), m_quadTexBgl,
                                                  Span<const rhi::BindGroupEntry>(entries, 8u)}),
                texBg);
        } else {
            ++stats.meshDraws;
            const rhi::TextureHandle srcTex = b.textureSlotCount > 0u ? b.textureSlots[0] : rhi::TextureHandle{};
            Result<rhi::TextureViewHandle> tv = resolveAndRegisterView(srcTex);
            if (tv.IsErr()) {
                step = tv.GetError();
                break;
            }
            const rhi::SamplerHandle samp = b.key.sampler.IsValid() ? b.key.sampler : m_nearestSampler;
            const rhi::BindGroupEntry entries[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(tv.Value())},
                {1u, rhi::BindGroupResource::FromSampler(samp)},
            };
            step = TakeHandle(
                m_impl->batchFrames.ResolveGroup({StringView("Runtime2D.MeshBG"), m_meshTexBgl,
                                                  Span<const rhi::BindGroupEntry>(entries, 2u)}),
                texBg);
        }
        if (step.IsOk()) {
            const rhi::BindGroupHandle pair[2] = {texBg, slot.viewportBg};
            step = m_impl->batchFrames.AddBatch(Span<const rhi::BindGroupHandle>(pair, 2u), 0u);
        }
    }

    // Step 4: Prepare Batcher2D (allowStallReclaim=false, completeFinalSubmission=false, Load after PreWorld2D clear).
    ViewportUboData vpUbo{};
    vpUbo.invHalfW = 2.0f / static_cast<float>(m_width);
    vpUbo.invHalfH = 2.0f / static_cast<float>(m_height);
    vpUbo.flipV = (m_device->GetBackendType() == rhi::BackendType::WebGL2) ? 1.0f : 0.0f;
    vpUbo.pad = 0.0f;

    if (step.IsOk() && !batches.IsEmpty()) {
        render::BatchSubmitConfig scfg{};
        scfg.device = m_device;
        scfg.colorTarget = targetView;
        scfg.targetExtent = rhi::Extent2D{m_width, m_height};
        scfg.instanceGpuBuffer = slot.instanceBuf;
        scfg.meshVertexGpuBuffer = slot.meshVertBuf;
        scfg.meshIndex16GpuBuffer = slot.meshIdx16Buf;
        scfg.meshIndex32GpuBuffer = slot.meshIdx32Buf;
        scfg.initialColorLoadOp = rhi::LoadOp::Load; // PreWorld2D ClearTargetPass clears the target.
        scfg.clearColor = clearColor;
        scfg.uploadChunkBytes = bcfg.uploadChunkBytes;
        // C10-01: Formal presenting path NEVER enables stall reclaim or final WaitIdle!
        scfg.allowStallReclaim = false;
        scfg.completeFinalSubmission = false;
        scfg.bindings = m_impl->batchFrames.Bindings();
        if (slot.uboDirty) {
            scfg.constants = render::BatchUpload2D{
                slot.viewportUbo, 0u,
                Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(&vpUbo), sizeof(vpUbo)), 0u};
        }
        step = batcher.Prepare(graphics, scfg);
    }

    // Step 5: Execute unified C09 7-slot RenderPipeline via ExecuteSegmentedFrame (deferStateCommit=true semantics).
    render::SegmentedSubmitResult segResult{};
    uint64_t presentStartNs = encodeStartNs;
    uint64_t presentEndNs = encodeStartNs;
    if (step.IsOk()) {
        m_impl->passState.targetTex = targetTex;
        m_impl->passState.targetView = targetView;
        m_impl->passState.clearColor = clearColor;
        m_impl->passState.batcher = &batcher;
        m_impl->passState.instanceBuf = slot.instanceBuf;
        m_impl->passState.meshVertBuf = slot.meshVertBuf;
        m_impl->passState.meshIdx16Buf = slot.meshIdx16Buf;
        m_impl->passState.meshIdx32Buf = slot.meshIdx32Buf;
        m_impl->passState.viewportUbo = slot.viewportUbo;
        m_impl->passState.hasInstances = instBytes > 0u;
        m_impl->passState.hasMeshVerts = vertBytes > 0u;
        m_impl->passState.hasMeshIdx16 = idx16Bytes > 0u;
        m_impl->passState.hasMeshIdx32 = idx32Bytes > 0u;
        m_impl->passState.whiteTex = m_whiteTex;
        m_impl->passState.faultMode = m_impl->faultMode;
        m_impl->passState.recordedResult = render::BatchSubmitResult{};

        const bool splitTwoSegments =
            !batches.IsEmpty() && (m_impl->faultMode == RenderGraphFaultMode::ForceTwoSegmentSplit ||
                                   m_impl->faultMode == RenderGraphFaultMode::FailSecondSegmentPreSubmit);
        const uint32_t enabledPassCount = batches.IsEmpty() ? 1u : 2u;
        const uint32_t segCount = splitTwoSegments ? 2u : 1u;

        render::FrameSegmentSpec segSpecs[2]{};
        for (uint32_t s = 0u; s < segCount && step.IsOk(); ++s) {
            step = m_impl->segEncoders[s].Initialize(*m_device, m_allocator, {});
        }
        if (step.IsOk()) {
            if (segCount == 1u) {
                segSpecs[0] = render::FrameSegmentSpec{0u, enabledPassCount, &m_impl->segEncoders[0],
                                                       &m_impl->segCmdBufs[0]};
            } else {
                segSpecs[0] = render::FrameSegmentSpec{0u, 1u, &m_impl->segEncoders[0], &m_impl->segCmdBufs[0]};
                segSpecs[1] = render::FrameSegmentSpec{1u, 1u, &m_impl->segEncoders[1], &m_impl->segCmdBufs[1]};
            }

            struct PreSubmitCtx {
                rhi::IDevice* device = nullptr;
                const render::Batcher2D* batcher = nullptr;
                Renderer2DImpl* impl = nullptr;
                uint32_t uploadSegmentIndex = 0u;
                bool hasBatches = false;
                uint64_t uploadedBytes = 0u;
                uint64_t* presentStartNs = nullptr;
            } preCtx{m_device, &batcher, m_impl, segCount == 2u ? 1u : 0u, !batches.IsEmpty(), 0u, &presentStartNs};

            auto preSubmitFn = [](rhi::u32 segIdx, void* raw) noexcept -> Result<void> {
                auto* pc = static_cast<PreSubmitCtx*>(raw);
                if (segIdx == 0u && pc->presentStartNs != nullptr) {
                    *pc->presentStartNs = pc->impl->SampleClockNs();
                }
                if (segIdx == 1u && pc->impl->faultMode == RenderGraphFaultMode::FailSecondSegmentPreSubmit) {
                    return Result<void>::Failure(
                        MakeRendererError(ErrorCode::InternalError, "injected second segment pre-submit failure", 61u));
                }
                if (pc->hasBatches && segIdx == pc->uploadSegmentIndex) {
                    const Span<const render::BatchUpload2D> uploads = pc->batcher->Uploads();
                    for (size_t i = 0u; i < uploads.Size(); ++i) {
                        if (pc->impl->faultMode == RenderGraphFaultMode::FailMidUpload &&
                            (i == 1u || (uploads.Size() == 1u && i == 0u))) {
                            return Result<void>::Failure(
                                MakeRendererError(ErrorCode::IOError, "injected mid-upload failure", 62u));
                        }
                        const render::BatchUpload2D& u = uploads[i];
                        Result<void> wr = pc->device->WriteBuffer(u.buffer, u.offset, u.bytes);
                        if (wr.IsErr()) {
                            return wr;
                        }
                        pc->uploadedBytes += static_cast<uint64_t>(u.bytes.Size());
                    }
                }
                return Result<void>::Success();
            };

            auto seedTexture = [&](rhi::TextureHandle tex) noexcept {
                if (!tex.IsValid()) {
                    return;
                }
                rhi::ResourceStateTracker& tracker = m_impl->renderPipeline.StateTracker();
                if (!tracker.HasResource(rhi::ResourceKind::Texture, tex.value)) {
                    const Result<rhi::NormalizedTextureDesc> td = m_device->GetTextureDesc(tex);
                    if (td.IsErr()) {
                        return;
                    }
                    (void)tracker.RegisterTexture(tex.value, td.Value());
                }
                const Result<rhi::ResourceSnapshot> q =
                    tracker.Query(rhi::ResourceKind::Texture, tex.value, 0u, 0u, rhi::TextureAspect::Color, false);
                if (q.IsOk() && !q.Value().contentsValid) {
                    rhi::ResourceUse initUse{};
                    initUse.kind = rhi::ResourceKind::Texture;
                    initUse.handle = tex.value;
                    initUse.stages = rhi::PipelineStage::Transfer;
                    initUse.access = rhi::AccessFlags::TransferWrite;
                    initUse.layout = rhi::ResourceLayout::CopyDst;
                    initUse.writes = true;
                    initUse.needsOldContents = false;
                    initUse.fullCoverage = true;
                    initUse.initializesContents = true;
                    initUse.baseMipLevel = 0u;
                    initUse.mipLevelCount = 1u;
                    initUse.baseArrayLayer = 0u;
                    initUse.layerCount = 1u;
                    initUse.aspect = rhi::TextureAspect::Color;
                    if (tracker.BeginScope(++m_impl->externalSeedScopeId).IsOk()) {
                        (void)tracker.RecordUse(initUse);
                        if (tracker.EndScope().IsOk()) {
                            tracker.CommitSubmission();
                        } else {
                            tracker.AbortSubmission();
                        }
                    }
                }
            };
            rhi::BufferHandle newlySeededSlotBufs[8]{};
            uint32_t newlySeededSlotBufCount = 0u;
            auto seedBuffer = [&](rhi::BufferHandle buf, bool trackRollback) noexcept {
                if (!buf.IsValid()) {
                    return;
                }
                rhi::ResourceStateTracker& tracker = m_impl->renderPipeline.StateTracker();
                const Result<rhi::NormalizedBufferDesc> bd = m_device->GetBufferDesc(buf);
                if (bd.IsErr()) {
                    return;
                }
                const uint64_t bufSize = bd.Value().size;
                if (!tracker.HasResource(rhi::ResourceKind::Buffer, buf.value)) {
                    (void)tracker.RegisterBuffer(buf.value, bufSize);
                }
                const Result<bool> valid = tracker.IsBufferRangeValid(buf.value, 0u, bufSize, false);
                if (valid.IsOk() && !valid.Value()) {
                    rhi::ResourceUse initUse{};
                    initUse.kind = rhi::ResourceKind::Buffer;
                    initUse.handle = buf.value;
                    initUse.stages = rhi::PipelineStage::Transfer;
                    initUse.access = rhi::AccessFlags::TransferWrite;
                    initUse.writes = true;
                    initUse.needsOldContents = false;
                    initUse.fullCoverage = true;
                    initUse.initializesContents = true;
                    initUse.offset = 0u;
                    initUse.sizeBytes = 0u;
                    if (tracker.BeginScope(++m_impl->externalSeedScopeId).IsOk()) {
                        (void)tracker.RecordUse(initUse);
                        if (tracker.EndScope().IsOk()) {
                            tracker.CommitSubmission();
                            if (trackRollback && newlySeededSlotBufCount < 8u) {
                                newlySeededSlotBufs[newlySeededSlotBufCount++] = buf;
                            }
                        } else {
                            tracker.AbortSubmission();
                        }
                    }
                }
            };

            // Seed already-completed texture uploads and dynamic frame slot buffers; any newly seeded
            // slot buffer is explicitly invalidated in ResourceStateTracker if upload or submit fails!
            seedTexture(m_whiteTex);
            seedTexture(m_spriteAtlasTex);
            seedTexture(m_particleTex);
            seedTexture(m_trailTex);
            for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
                seedTexture(m_impl->externalViews[i].texture);
            }
            seedBuffer(slot.viewportUbo, !slot.uboValidInTracker);
            if (instBytes > 0u) {
                seedBuffer(slot.instanceBuf, !slot.instanceValidInTracker);
            }
            if (vertBytes > 0u) {
                seedBuffer(slot.meshVertBuf, !slot.meshVertValidInTracker);
            }
            if (idx16Bytes > 0u) {
                seedBuffer(slot.meshIdx16Buf, !slot.meshIdx16ValidInTracker);
            }
            if (idx32Bytes > 0u) {
                seedBuffer(slot.meshIdx32Buf, !slot.meshIdx32ValidInTracker);
            }
            for (size_t bi = 0u; bi < batches.Size(); ++bi) {
                const render::DrawBatch2D& b = batches[bi];
                if (b.usesExternalGpuBuffers) {
                    seedBuffer(b.externalVertexBuffer, false);
                    seedBuffer(b.externalIndexBuffer, false);
                }
                for (uint32_t s = 0u; s < b.textureSlotCount && s < 4u; ++s) {
                    seedTexture(b.textureSlots[s]);
                }
            }

            m_impl->renderWorld.SetFrameIndex(++m_impl->graphFrameIndex);
            render::RenderContext rctx{};
            rctx.device = m_device;
            rctx.encoder = &m_impl->segEncoders[0];
            rctx.renderWorld = &m_impl->renderWorld;
            rctx.activeViewport = &m_impl->viewport;
            rctx.sceneColorView = targetView;
            rctx.frameIndex = m_impl->graphFrameIndex;
            rctx.clockNowNs = &Renderer2DImpl::SampleClockStatic;
            rctx.clockUserData = m_impl;
            rctx.deferStateCommit = true;
            rctx.resourceVersionHint = m_impl->graphResourceVersion;

            step = m_impl->renderPipeline.ExecuteSegmentedFrame(
                rctx, Span<const render::FrameSegmentSpec>(segSpecs, segCount), preSubmitFn, &preCtx, segResult);
            presentEndNs = m_impl->SampleClockNs();

            if (step.IsOk()) {
                slot.uboDirty = false;
                slot.uboValidInTracker = true;
                if (instBytes > 0u) {
                    slot.instanceValidInTracker = true;
                }
                if (vertBytes > 0u) {
                    slot.meshVertValidInTracker = true;
                }
                if (idx16Bytes > 0u) {
                    slot.meshIdx16ValidInTracker = true;
                }
                if (idx32Bytes > 0u) {
                    slot.meshIdx32ValidInTracker = true;
                }
                stats.chunksSubmitted = segResult.succeededSegments;
                stats.drawCalls = m_impl->passState.recordedResult.drawCallsEncoded;
                stats.uploadBytes = preCtx.uploadedBytes;
                stats.submissionToken = segResult.lastValidPrefixToken;
            } else {
                // P1-03: Partial upload or frame failure MUST NEVER leave unuploaded/partially-uploaded buffers
                // marked validly initialized in ResourceStateTracker!
                rhi::ResourceStateTracker& tracker = m_impl->renderPipeline.StateTracker();
                for (uint32_t i = 0u; i < newlySeededSlotBufCount; ++i) {
                    tracker.InvalidateResourceContents(rhi::ResourceKind::Buffer, newlySeededSlotBufs[i].value, 0u, 0u);
                }
                if (m_impl->faultMode == RenderGraphFaultMode::FailMidUpload) {
                    const Span<const render::BatchUpload2D> uploads = batcher.Uploads();
                    for (size_t i = 0u; i < uploads.Size(); ++i) {
                        tracker.InvalidateResourceContents(rhi::ResourceKind::Buffer, uploads[i].buffer.value, 0u, 0u);
                    }
                    slot.uboValidInTracker = false;
                    slot.instanceValidInTracker = false;
                    slot.meshVertValidInTracker = false;
                    slot.meshIdx16ValidInTracker = false;
                    slot.meshIdx32ValidInTracker = false;
                }
                stats.chunksSubmitted = segResult.succeededSegments;
                stats.submissionToken = segResult.lastValidPrefixToken;
            }
        }
    } else {
        presentEndNs = m_impl->SampleClockNs();
    }

    // Step 6: End BatchFrames2D with last valid prefix token (or empty token if zero segments were submitted).
    const rhi::SubmissionToken retireToken = segResult.lastValidPrefixToken;
    (void)m_impl->batchFrames.EndFrame(retireToken);
    if (retireToken.IsValid()) {
        slot.inFlightToken = retireToken;
        m_impl->lastSubmittedFrameToken = retireToken;
    }

    // Release per-frame views on caller-owned external textures (e.g., UiSystem glyph atlas pages / UI textures)
    // immediately after EndFrame so the owner can freely destroy/evict its textures between frames (DPR changes,
    // modal window close, locale switch, shutdown) without RHI rejecting DestroyTexture due to a lingering view.
    // RHI DeviceBase::BeginDestroy automatically defers actual backend destruction behind retireToken (0 WaitIdle).
    ReleaseExternalTextureViews();

    // Step 7: Record C09 + C10 telemetry and encode/present cost breakdown.
    const render::FramePlanStats& ps = m_impl->renderPipeline.LastPlanStats();
    const render::BatchFrameStats2D bfs = m_impl->batchFrames.Stats();
    RenderGraphTelemetry& tel = m_impl->lastTelemetry;
    tel.enabledPassCount = ps.enabledPassCount;
    tel.declaredUseCount = ps.declaredUseCount;
    tel.dependencyEdgeCount = ps.edgeCount;
    tel.barrierCount = ps.barrierCount;
    tel.planCacheHits = ps.cacheHitCount;
    tel.planCacheMisses = ps.cacheMissCount;
    tel.planRecompiles = ps.recompileCount;
    tel.lastInvalidationMask = static_cast<uint32_t>(ps.invalidationReasons);
    tel.lastTotalSegments = segResult.totalSegments;
    tel.lastSucceededSegments = segResult.succeededSegments;
    tel.lastFailedSegmentIndex = segResult.failedSegmentIndex;
    tel.lastAllSegmentsSucceeded = segResult.allSucceeded;
    tel.lastPresented = step.IsOk();
    tel.lastPartialExecutionSuspected = segResult.partialExecutionSuspected;
    tel.lastValidPrefixToken = retireToken;
    tel.lastFailureCode = step.IsErr() ? static_cast<uint32_t>(step.Code()) : 0u;
    tel.lastFailedPassOrdinal = m_impl->renderPipeline.LastFailure().passOrdinal;
    tel.bindGroupCacheLimit = static_cast<uint32_t>(bfs.cacheLimit);
    tel.bindGroupCacheLive = static_cast<uint32_t>(bfs.cachedGroups);
    tel.bindGroupCacheHits = bfs.hits;
    tel.bindGroupCacheCreates = bfs.creates;
    tel.bindGroupCacheEvictions = bfs.evictions;
    tel.busyFrameRejections = bfs.busyFrames;
    tel.activeFrameSlot = slotIdx;
    tel.deviceGeneration = m_deviceGeneration;
    tel.renderGraphCompileNs = ps.compileDurationAvailable ? ps.compileDurationNs : 0u;
    tel.encodeDurationNs = presentStartNs >= encodeStartNs ? (presentStartNs - encodeStartNs) : 0u;
    tel.presentDurationNs = presentEndNs >= presentStartNs ? (presentEndNs - presentStartNs) : 0u;

    stats.waitIdleCalls = m_waitIdleCalls;
    stats.readbackCount = m_readbackCount;
    if (outStats != nullptr) {
        *outStats = stats;
    }
    return step;
}

Result<void> Renderer2D::ReadbackRGBA8(Span<uint8_t> outRgba) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 10u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before ReadbackRGBA8", 10u));
    }
    if (!m_colorTex.IsValid()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "offscreen target unavailable", 10u));
    }
    const size_t requiredBytes = static_cast<size_t>(m_width) * static_cast<size_t>(m_height) * 4u;
    if (outRgba.Size() < requiredBytes) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfCapacity, "readback buffer too small", 11u));
    }

    // Explicit on-demand synchronization ONLY on requested readback.
    const Result<void> waited = m_device->WaitIdle();
    ++m_waitIdleCalls;
    if (waited.IsErr()) {
        return waited;
    }

    if (m_readbackProvider != nullptr) {
        const Result<void> rb = m_readbackProvider->ReadTextureRGBA8(m_colorTex, m_width, m_height,
                                                                     outRgba.Subspan(0u, requiredBytes));
        if (rb.IsErr()) {
            return rb;
        }
    } else if (m_device->GetBackendType() == rhi::BackendType::Null) {
        memset(outRgba.Data(), 0, requiredBytes);
    } else {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::UnsupportedPlatform, "no IReadbackProvider attached for GPU backend", 12u));
    }

    ++m_readbackCount;
    m_readbackPending = false;
    return Result<void>::Success();
}

Result<bool> Renderer2D::ConsumePendingReadback(Span<uint8_t> outRgba) noexcept {
    if (!m_readbackPending) {
        return Result<bool>::Success(false);
    }
    const Result<void> rb = ReadbackRGBA8(outRgba);
    if (rb.IsErr()) {
        return rb.GetError();
    }
    return Result<bool>::Success(true);
}

} // namespace nova::runtime2d
