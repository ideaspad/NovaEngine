#include "renderer_2d.hpp"

#include "memory/ownership.hpp"

#include <new>
#include <string.h>

#include "asset_manager.hpp"
#include "batch_frames2d.hpp"
#include "commands/command_encoder.hpp"
#include "cooked_bundle.hpp"
#include "core/pipeline_cache.hpp"
#include "core/render_pipeline.hpp"
#include "core/viewport.hpp"
#include "hydration.hpp"
#include "png_decoder_2d.hpp"
#include "presentation/assembly/material_pipeline_registry.hpp"
#if defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN) || defined(NOVA_BACKEND_D3D12) || defined(NOVA_BACKEND_METAL)
#define NOVA_R2D_NATIVE_PACKAGE 1
#else
#define NOVA_R2D_NATIVE_PACKAGE 0
#include "runtime2d_shaders.hpp"
#endif
#include "shader/shader_runtime.hpp"
#include "shader/warmup_manifest.hpp"

namespace nova::runtime2d {
namespace {

inline constexpr uint64_t kSpriteAtlasAssetGuid = UINT64_C(0x5232445350520001);
inline constexpr size_t kBindGroupCacheLimit = 128u;
inline constexpr size_t kMaxExternalViewCache = 128u;
inline constexpr size_t kMaxProjectTextures = 64u;
inline constexpr uint32_t kMaxOffscreenGpuTargets = 16u;
inline constexpr uint32_t kOffscreenBindGroupCacheLimit = 64u;
inline constexpr uint32_t kPostInstanceCount = 16u;
inline constexpr uint32_t kPostBlurHOffset = 0u;
inline constexpr uint32_t kPostBlurVOffset = 5u;
inline constexpr uint32_t kPostCompSceneOffset = 10u;
inline constexpr uint32_t kPostCompBlurOffset = 11u;
inline constexpr uint32_t kPostBlitOffset = 12u;

#if defined(__GNUC__) || defined(__clang__)
#define R2D_NOINLINE __attribute__((noinline))
#else
#define R2D_NOINLINE
#endif

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
#define R2D_LABEL(lit) StringView{}
#define R2D_CSTR(lit) static_cast<const char*>(nullptr)

[[nodiscard]] R2D_NOINLINE Error MakeRendererErrorCode(ErrorCode code, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}

[[nodiscard]] inline Error MakeRendererError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return MakeRendererErrorCode(code, position);
}
#else
#define R2D_LABEL(lit) StringView(lit)
#define R2D_CSTR(lit) (lit)

[[nodiscard]] R2D_NOINLINE Error MakeRendererError(ErrorCode code, const char* message,
                                                   uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.Renderer2D"), StringView(message), position};
}
#endif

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
    // Matches the two std140 float4 rows in both built-in vertex stages.
    float x[4]{};
    float y[4]{};
};
static_assert(sizeof(ViewportUboData) == 32u);

// One segmented upload per slot. Keep the two immutable binding ranges distinct even
// when world and screen batches interleave. Padding is initialized before every upload.
struct CanvasFrameData {
    ViewportUboData screen{};
    uint8_t padding[256u - sizeof(ViewportUboData)]{};
    ViewportUboData world{};
};
static_assert(offsetof(CanvasFrameData, world) == 256u);

struct PostViewportData {
    ViewportUboData full{};
    uint8_t padding[256u - sizeof(ViewportUboData)]{};
    ViewportUboData half{};
};
static_assert(offsetof(PostViewportData, half) == 256u);

[[nodiscard]] constexpr uint32_t PackAbgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) | (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(a) << 24u);
}

[[nodiscard]] inline bool BackendUsesBottomLeftFbo(rhi::BackendType backend) noexcept {
    // WebGL2 and Android GLES3 share BackendType::WebGL2 (value 2) and bottom-left FBO texture origin.
    return backend == rhi::BackendType::WebGL2;
}

[[nodiscard]] R2D_NOINLINE Result<Array<uint8_t>> PackNrg1Texture(AllocatorContext alloc, uint32_t width,
                                                                  uint32_t height,
                                                                  Span<const uint8_t> rgbaPixels,
                                                                  Array<uint8_t>* scratch = nullptr) noexcept {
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
    if (scratch) {
        out = std::move(*scratch);
        out.Clear();
    }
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
        uint32_t deviceGeneration = 0u;
        rhi::SubmissionToken lastUsedToken{};
        uint64_t lastUsedFrame = 0u;
    };

    struct RetiredExternalViewEntry {
        rhi::TextureViewHandle view{};
        rhi::SubmissionToken retireToken{};
        uint32_t deviceEpoch = 0u;
    };

    struct ProjectTextureEntry {
        uint64_t assetId = 0u;
        uint32_t width = 0u;
        uint32_t height = 0u;
        bool premultiplied = false;
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        uint64_t viewGen = 1u;
        Array<uint8_t> cachedRgba;

        explicit ProjectTextureEntry(AllocatorContext alloc) noexcept : cachedRgba(alloc) {}
        ProjectTextureEntry(ProjectTextureEntry&&) noexcept = default;
        ProjectTextureEntry& operator=(ProjectTextureEntry&&) noexcept = default;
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
    };

    struct FramePassState {
        rhi::TextureHandle worldTargetTex{};
        rhi::TextureViewHandle worldTargetView{};
        rhi::TextureHandle finalTargetTex{};
        rhi::TextureViewHandle finalTargetView{};
        rhi::Extent2D targetExtent{0u, 0u};
        rhi::Extent2D blurExtent{0u, 0u};
        rhi::ColorF clearColor{0.0f, 0.0f, 0.0f, 1.0f};
        const render::Batcher2D* batcher = nullptr;
        size_t worldBatchBegin = 0u;
        size_t worldBatchEnd = 0u;
        size_t uiBatchBegin = 0u;
        size_t uiBatchEnd = 0u;
        bool splitWorldAndUi = false;
        bool modalBackdropBlurEnabled = false;
        bool blurActive = false;
        bool captureWorld = false;
        bool captureFullFrame = false;
        rhi::BufferHandle instanceBuf{};
        rhi::BufferHandle meshVertBuf{};
        rhi::BufferHandle meshIdx16Buf{};
        rhi::BufferHandle meshIdx32Buf{};
        rhi::BufferHandle viewportUbo{};
        size_t instanceBytes = 0u;
        size_t meshVertBytes = 0u;
        size_t meshIdx16Bytes = 0u;
        size_t meshIdx32Bytes = 0u;
        bool hasInstances = false;
        bool hasMeshVerts = false;
        bool hasMeshIdx16 = false;
        bool hasMeshIdx32 = false;
        rhi::TextureHandle whiteTex{};
        // TD-020 Path B / Path C textures, pipelines, and post-process buffers.
        rhi::TextureHandle blurSceneTex{};
        rhi::TextureViewHandle blurSceneView{};
        rhi::TextureHandle blurTexX{};
        rhi::TextureViewHandle blurViewX{};
        rhi::TextureHandle blurTexY{};
        rhi::TextureViewHandle blurViewY{};
        rhi::TextureHandle worldCaptureTex{};
        rhi::TextureViewHandle worldCaptureView{};
        rhi::TextureHandle fullCaptureTex{};
        rhi::TextureViewHandle fullCaptureView{};
        rhi::BufferHandle postInstanceBuf{};
        rhi::BufferHandle postViewportUbo{};
        rhi::BindGroupHandle postFullVpBg{};
        rhi::BindGroupHandle postHalfVpBg{};
        rhi::BindGroupHandle blurHBg{};
        rhi::BindGroupHandle blurVBg{};
        rhi::BindGroupHandle compSceneBg{};
        rhi::BindGroupHandle compBlurBg{};
        rhi::BindGroupHandle worldCapBg{};
        rhi::BindGroupHandle fullCapBg{};
        rhi::RenderPipelineHandle quadOpaquePipeline{};
        rhi::RenderPipelineHandle quadAlphaPipeline{};
        rhi::RenderPipelineHandle quadAdditivePipeline{};
        RenderGraphFaultMode faultMode = RenderGraphFaultMode::None;
        render::BatchSubmitResult recordedResult{};
    };

    [[nodiscard]] static Result<void> DeclareBatchRangeUses(const FramePassState& st, size_t beginBatch,
                                                            size_t endBatch, bool allowFaultOmit,
                                                            render::PassUsageList& out) noexcept {
        Result<void> r = Result<void>::Success();
        if (beginBatch >= endBatch || st.batcher == nullptr) {
            return r;
        }
        if (st.viewportUbo.IsValid()) {
            r = out.Add(render::PassUsage::BufferRead(st.viewportUbo.value, rhi::PipelineStage::VertexShader,
                                                      rhi::AccessFlags::UniformRead, 0u, sizeof(CanvasFrameData)));
            if (r.IsErr()) {
                return r;
            }
        }
        if (st.hasInstances && st.instanceBuf.IsValid() && st.instanceBytes > 0u) {
            render::PassUsage u = render::PassUsage::BufferRead(
                st.instanceBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead, 0u,
                static_cast<uint64_t>(st.instanceBytes));
            u.dynamicSize = true;
            r = out.Add(u);
            if (r.IsErr()) {
                return r;
            }
        }
        if (st.hasMeshVerts && st.meshVertBuf.IsValid() && st.meshVertBytes > 0u) {
            render::PassUsage u = render::PassUsage::BufferRead(
                st.meshVertBuf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::VertexBufferRead, 0u,
                static_cast<uint64_t>(st.meshVertBytes));
            u.dynamicSize = true;
            r = out.Add(u);
            if (r.IsErr()) {
                return r;
            }
        }
        if (st.hasMeshIdx16 && st.meshIdx16Buf.IsValid() && st.meshIdx16Bytes > 0u) {
            render::PassUsage u = render::PassUsage::BufferRead(
                st.meshIdx16Buf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexBufferRead, 0u,
                static_cast<uint64_t>(st.meshIdx16Bytes));
            u.dynamicSize = true;
            r = out.Add(u);
            if (r.IsErr()) {
                return r;
            }
        }
        if (st.hasMeshIdx32 && st.meshIdx32Buf.IsValid() && st.meshIdx32Bytes > 0u) {
            render::PassUsage u = render::PassUsage::BufferRead(
                st.meshIdx32Buf.value, rhi::PipelineStage::VertexInput, rhi::AccessFlags::IndexBufferRead, 0u,
                static_cast<uint64_t>(st.meshIdx32Bytes));
            u.dynamicSize = true;
            r = out.Add(u);
            if (r.IsErr()) {
                return r;
            }
        }

        // Collect deduplicated sampled textures and external buffers referenced by batches in [beginBatch, endBatch).
        // P1-03: Never silently drop over-capacity declarations; fail explicitly with OutOfCapacity.
        rhi::TextureHandle declaredTex[64]{};
        uint32_t declaredTexCount = 0u;
        auto addTex = [&](rhi::TextureHandle t) noexcept -> Result<void> {
            const rhi::TextureHandle resolved = t.IsValid() ? t : st.whiteTex;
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

        struct DeclaredExtBufRange {
            rhi::BufferHandle buf{};
            rhi::AccessFlags access = rhi::AccessFlags::None;
            uint64_t offset = 0u;
            uint64_t sizeBytes = 0u;
        };
        DeclaredExtBufRange declaredExtBuf[32]{};
        uint32_t declaredExtBufCount = 0u;
        auto addExtBuf = [&](rhi::BufferHandle b, rhi::AccessFlags access, uint64_t offset,
                             uint64_t sizeBytes) noexcept -> Result<void> {
            if (!b.IsValid() || sizeBytes == 0u) {
                return Result<void>::Success();
            }
            for (uint32_t i = 0u; i < declaredExtBufCount; ++i) {
                if (declaredExtBuf[i].buf == b && declaredExtBuf[i].access == access &&
                    declaredExtBuf[i].offset == offset && declaredExtBuf[i].sizeBytes == sizeBytes) {
                    return Result<void>::Success();
                }
            }
            if (declaredExtBufCount >= 32u) {
                return Result<void>::Failure(MakeRendererError(
                    ErrorCode::OutOfCapacity, "pass exceeds 32 distinct external buffer declarations", 36u));
            }
            declaredExtBuf[declaredExtBufCount++] = DeclaredExtBufRange{b, access, offset, sizeBytes};
            return out.Add(
                render::PassUsage::BufferRead(b.value, rhi::PipelineStage::VertexInput, access, offset, sizeBytes));
        };

        const Span<const render::DrawBatch2D> batches = st.batcher->Batches();
        for (size_t i = beginBatch; i < endBatch && i < batches.Size(); ++i) {
            const render::DrawBatch2D& b = batches[i];
            if (b.kind == render::Draw2DKind::InstancedQuad48B) {
                r = addTex(st.whiteTex);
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
                const rhi::TextureHandle srcTex = b.textureSlotCount > 0u ? b.textureSlots[0] : st.whiteTex;
                r = addTex(srcTex);
                if (r.IsErr()) {
                    return r;
                }
                if (b.usesExternalGpuBuffers) {
                    const uint64_t vbBytes = static_cast<uint64_t>(b.vertexCount) * sizeof(render::Vertex2D);
                    r = addExtBuf(b.externalVertexBuffer, rhi::AccessFlags::VertexBufferRead, 0u, vbBytes);
                    if (r.IsErr()) {
                        return r;
                    }
                    const uint64_t idxElemBytes = (b.indexFormat == rhi::IndexFormat::Uint16) ? 2u : 4u;
                    const uint64_t ibOffset = static_cast<uint64_t>(b.externalIndexOffset) * idxElemBytes;
                    const uint64_t ibBytes = static_cast<uint64_t>(b.elementCount) * idxElemBytes;
                    r = addExtBuf(b.externalIndexBuffer, rhi::AccessFlags::IndexBufferRead, ibOffset, ibBytes);
                    if (r.IsErr()) {
                        return r;
                    }
                }
            }
        }

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        const uint32_t startIdx =
            (allowFaultOmit && st.faultMode == RenderGraphFaultMode::OmitSampledTextureDecl && declaredTexCount > 0u)
                ? 1u
                : 0u;
#else
        (void)allowFaultOmit;
        const uint32_t startIdx = 0u;
#endif
        for (uint32_t i = startIdx; i < declaredTexCount; ++i) {
            r = out.Add(render::PassUsage::SampledTextureRead(declaredTex[i].value,
                                                              rhi::PipelineStage::FragmentShader));
            if (r.IsErr()) {
                return r;
            }
        }
        return Result<void>::Success();
    }

    [[nodiscard]] static Result<void> EncodePostQuadDraw(rhi::CommandEncoder& enc, rhi::Extent2D extent,
                                                         rhi::RenderPipelineHandle pipeline,
                                                         rhi::BindGroupHandle texBg, rhi::BindGroupHandle vpBg,
                                                         rhi::BufferHandle instBuf, uint32_t firstInstanceOffset,
                                                         uint32_t instanceCount) noexcept {
        Result<void> step = enc.SetViewport(rhi::ViewportRect{
            0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f});
        if (step.IsOk()) {
            step = enc.SetScissor(rhi::Rect2D{0, 0, extent.width, extent.height});
        }
        if (step.IsOk()) {
            step = enc.SetPipeline(pipeline);
        }
        if (step.IsOk()) {
            step = enc.SetBindGroup(0u, texBg);
        }
        if (step.IsOk()) {
            step = enc.SetBindGroup(1u, vpBg);
        }
        if (step.IsOk()) {
            const uint64_t byteOffset = static_cast<uint64_t>(firstInstanceOffset) * sizeof(render::Instance2D);
            const uint64_t byteSize = static_cast<uint64_t>(instanceCount) * sizeof(render::Instance2D);
            step = enc.SetVertexBuffer(0u, instBuf, byteOffset, byteSize);
        }
        if (step.IsOk()) {
            step = enc.Draw(6u, instanceCount, 0u, 0u);
        }
        return step;
    }

    class ClearTargetPass final : public render::IRenderPass {
    public:
        explicit ClearTargetPass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.PreWorld2D.Clear"); }
        render::PassSlot Slot() const override { return render::PassSlot::PreWorld2D; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->worldTargetTex.IsValid() && m_state->worldTargetView.IsValid();
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->worldTargetView.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->worldTargetView;
            outDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = m_state->clearColor;
            outDesc.hasDepthStencil = false;
            outDesc.targetsDefaultFramebuffer = false;
            outDesc.surfaceExtent = m_state->targetExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->targetExtent.width, m_state->targetExtent.height};
            outDesc.usesStencil = false;
            outDesc.isEmptyClearOnly = true;
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r =
                out.Add(render::PassUsage::ColorAttachmentClear(m_state->worldTargetTex.value, rhi::StoreOp::Store));
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            if (r.IsOk() && m_state->faultMode == RenderGraphFaultMode::InjectFeedbackLoopDecl) {
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->worldTargetTex.value,
                                                                  rhi::PipelineStage::FragmentShader));
            }
#endif
            return r;
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            if (ctx.encoder->InRenderPass()) {
                return Result<void>::Success();
            }
            rhi::RenderPassColorAttachment colorAtt{};
            colorAtt.view = m_state->worldTargetView;
            colorAtt.loadOp = rhi::LoadOp::Clear;
            colorAtt.storeOp = rhi::StoreOp::Store;
            colorAtt.clearValue = m_state->clearColor;
            rhi::RenderPassDesc passDesc{};
            passDesc.label = R2D_LABEL("Runtime2D.PreWorld2D.ClearPass");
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
            return m_state != nullptr && m_state->batcher != nullptr &&
                   m_state->worldBatchEnd > m_state->worldBatchBegin;
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->worldTargetView.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->worldTargetView;
            outDesc.colorAttachments[0].loadOp = rhi::LoadOp::Load;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = m_state->clearColor;
            outDesc.hasDepthStencil = false;
            outDesc.targetsDefaultFramebuffer = false;
            outDesc.surfaceExtent = m_state->targetExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->targetExtent.width, m_state->targetExtent.height};
            outDesc.usesStencil = false;
            outDesc.isEmptyClearOnly = false;
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r =
                out.Add(render::PassUsage::ColorAttachmentLoad(m_state->worldTargetTex.value, rhi::StoreOp::Store));
            if (r.IsErr()) {
                return r;
            }
            return DeclareBatchRangeUses(*m_state, m_state->worldBatchBegin, m_state->worldBatchEnd, true, out);
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            Result<render::BatchSubmitResult> rec =
                ctx.encoder->InRenderPass()
                    ? m_state->batcher->RecordDrawsRange(*ctx.encoder, m_state->worldBatchBegin, m_state->worldBatchEnd)
                    : m_state->batcher->Record(*ctx.encoder);
            if (rec.IsErr()) {
                return rec.GetError();
            }
            m_state->recordedResult.drawCallsEncoded += rec.Value().drawCallsEncoded;
            m_state->recordedResult.instancedDrawsEncoded += rec.Value().instancedDrawsEncoded;
            m_state->recordedResult.indexedDrawsEncoded += rec.Value().indexedDrawsEncoded;
            return Result<void>::Success();
        }

    private:
        FramePassState* m_state = nullptr;
    };

    class WorldCapturePass final : public render::IRenderPass {
    public:
        explicit WorldCapturePass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.PostProcess.WorldCapture"); }
        render::PassSlot Slot() const override { return render::PassSlot::PostProcess; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->captureWorld && m_state->worldCaptureTex.IsValid() &&
                   m_state->worldCaptureView.IsValid();
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::Readback | render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->worldCaptureView.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->worldCaptureView;
            outDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f};
            outDesc.surfaceExtent = m_state->targetExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->targetExtent.width, m_state->targetExtent.height};
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r =
                out.Add(render::PassUsage::ColorAttachmentClear(m_state->worldCaptureTex.value, rhi::StoreOp::Store));
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->worldTargetTex.value,
                                                                  rhi::PipelineStage::FragmentShader));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->postViewportUbo.value,
                                                          rhi::PipelineStage::VertexShader,
                                                          rhi::AccessFlags::UniformRead, 0u, sizeof(ViewportUboData)));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(
                    m_state->postInstanceBuf.value, rhi::PipelineStage::VertexInput,
                    rhi::AccessFlags::VertexBufferRead,
                    static_cast<uint64_t>(kPostBlitOffset) * sizeof(render::Instance2D), sizeof(render::Instance2D)));
            }
            return r;
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            Result<void> step = EncodePostQuadDraw(*ctx.encoder, m_state->targetExtent, m_state->quadOpaquePipeline,
                                                   m_state->worldCapBg, m_state->postFullVpBg,
                                                   m_state->postInstanceBuf, kPostBlitOffset, 1u);
            if (step.IsOk()) {
                ++m_state->recordedResult.drawCallsEncoded;
            }
            return step;
        }

    private:
        FramePassState* m_state = nullptr;
    };

    class BlurHorizontalPass final : public render::IRenderPass {
    public:
        explicit BlurHorizontalPass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.PostProcess.ModalBlurH"); }
        render::PassSlot Slot() const override { return render::PassSlot::PostProcess; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->modalBackdropBlurEnabled && m_state->blurTexX.IsValid() &&
                   m_state->blurViewX.IsValid();
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::AllowCulling | render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->blurViewX.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->blurViewX;
            outDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = rhi::ColorF{0.0f, 0.0f, 0.0f, 0.0f};
            outDesc.surfaceExtent = m_state->blurExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->blurExtent.width, m_state->blurExtent.height};
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r = out.Add(
                render::PassUsage::TransientColorAttachmentClear(m_state->blurTexX.value, rhi::StoreOp::Store));
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->worldTargetTex.value,
                                                                  rhi::PipelineStage::FragmentShader));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(
                    m_state->postViewportUbo.value, rhi::PipelineStage::VertexShader, rhi::AccessFlags::UniformRead,
                    offsetof(PostViewportData, half), sizeof(ViewportUboData)));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(
                    m_state->postInstanceBuf.value, rhi::PipelineStage::VertexInput,
                    rhi::AccessFlags::VertexBufferRead,
                    static_cast<uint64_t>(kPostBlurHOffset) * sizeof(render::Instance2D),
                    5u * sizeof(render::Instance2D)));
            }
            return r;
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            Result<void> step = EncodePostQuadDraw(*ctx.encoder, m_state->blurExtent, m_state->quadAdditivePipeline,
                                                   m_state->blurHBg, m_state->postHalfVpBg, m_state->postInstanceBuf,
                                                   kPostBlurHOffset, 5u);
            if (step.IsOk()) {
                ++m_state->recordedResult.drawCallsEncoded;
            }
            return step;
        }

    private:
        FramePassState* m_state = nullptr;
    };

    class BlurVerticalPass final : public render::IRenderPass {
    public:
        explicit BlurVerticalPass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.PostProcess.ModalBlurV"); }
        render::PassSlot Slot() const override { return render::PassSlot::PostProcess; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->modalBackdropBlurEnabled && m_state->blurTexY.IsValid() &&
                   m_state->blurViewY.IsValid();
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::AllowCulling | render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->blurViewY.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->blurViewY;
            outDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = rhi::ColorF{0.0f, 0.0f, 0.0f, 0.0f};
            outDesc.surfaceExtent = m_state->blurExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->blurExtent.width, m_state->blurExtent.height};
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r = out.Add(
                render::PassUsage::TransientColorAttachmentClear(m_state->blurTexY.value, rhi::StoreOp::Store));
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->blurTexX.value,
                                                                  rhi::PipelineStage::FragmentShader));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(
                    m_state->postViewportUbo.value, rhi::PipelineStage::VertexShader, rhi::AccessFlags::UniformRead,
                    offsetof(PostViewportData, half), sizeof(ViewportUboData)));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(
                    m_state->postInstanceBuf.value, rhi::PipelineStage::VertexInput,
                    rhi::AccessFlags::VertexBufferRead,
                    static_cast<uint64_t>(kPostBlurVOffset) * sizeof(render::Instance2D),
                    5u * sizeof(render::Instance2D)));
            }
            return r;
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            Result<void> step = EncodePostQuadDraw(*ctx.encoder, m_state->blurExtent, m_state->quadAdditivePipeline,
                                                   m_state->blurVBg, m_state->postHalfVpBg, m_state->postInstanceBuf,
                                                   kPostBlurVOffset, 5u);
            if (step.IsOk()) {
                ++m_state->recordedResult.drawCallsEncoded;
            }
            return step;
        }

    private:
        FramePassState* m_state = nullptr;
    };

    class UiBatch2DPass final : public render::IRenderPass {
    public:
        explicit UiBatch2DPass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.ScreenCanvasUI.Batch2D"); }
        render::PassSlot Slot() const override { return render::PassSlot::ScreenCanvasUI; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->splitWorldAndUi &&
                   (m_state->blurActive || m_state->uiBatchEnd > m_state->uiBatchBegin);
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->finalTargetView.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->finalTargetView;
            outDesc.colorAttachments[0].loadOp = m_state->blurActive ? rhi::LoadOp::Clear : rhi::LoadOp::Load;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = m_state->clearColor;
            outDesc.surfaceExtent = m_state->targetExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->targetExtent.width, m_state->targetExtent.height};
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r = m_state->blurActive
                                 ? out.Add(render::PassUsage::ColorAttachmentClear(m_state->finalTargetTex.value,
                                                                                   rhi::StoreOp::Store))
                                 : out.Add(render::PassUsage::ColorAttachmentLoad(m_state->finalTargetTex.value,
                                                                                  rhi::StoreOp::Store));
            if (r.IsErr()) {
                return r;
            }
            if (m_state->blurActive) {
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->blurSceneTex.value,
                                                                  rhi::PipelineStage::FragmentShader));
                if (r.IsOk()) {
                    r = out.Add(render::PassUsage::SampledTextureRead(m_state->blurTexY.value,
                                                                      rhi::PipelineStage::FragmentShader));
                }
                if (r.IsOk()) {
                    r = out.Add(render::PassUsage::BufferRead(
                        m_state->postViewportUbo.value, rhi::PipelineStage::VertexShader, rhi::AccessFlags::UniformRead,
                        0u, sizeof(ViewportUboData)));
                }
                if (r.IsOk()) {
                    r = out.Add(render::PassUsage::BufferRead(
                        m_state->postInstanceBuf.value, rhi::PipelineStage::VertexInput,
                        rhi::AccessFlags::VertexBufferRead,
                        static_cast<uint64_t>(kPostCompSceneOffset) * sizeof(render::Instance2D),
                        2u * sizeof(render::Instance2D)));
                }
                if (r.IsErr()) {
                    return r;
                }
            }
            return DeclareBatchRangeUses(*m_state, m_state->uiBatchBegin, m_state->uiBatchEnd, false, out);
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            if (m_state->blurActive) {
                Result<void> comp = EncodePostQuadDraw(*ctx.encoder, m_state->targetExtent, m_state->quadOpaquePipeline,
                                                       m_state->compSceneBg, m_state->postFullVpBg,
                                                       m_state->postInstanceBuf, kPostCompSceneOffset, 1u);
                if (comp.IsErr()) {
                    return comp;
                }
                comp = EncodePostQuadDraw(*ctx.encoder, m_state->targetExtent, m_state->quadAlphaPipeline,
                                          m_state->compBlurBg, m_state->postFullVpBg, m_state->postInstanceBuf,
                                          kPostCompBlurOffset, 1u);
                if (comp.IsErr()) {
                    return comp;
                }
                m_state->recordedResult.drawCallsEncoded += 2u;
            }
            if (m_state->batcher != nullptr && m_state->uiBatchEnd > m_state->uiBatchBegin) {
                Result<render::BatchSubmitResult> rec =
                    m_state->batcher->RecordDrawsRange(*ctx.encoder, m_state->uiBatchBegin, m_state->uiBatchEnd);
                if (rec.IsErr()) {
                    return rec.GetError();
                }
                m_state->recordedResult.drawCallsEncoded += rec.Value().drawCallsEncoded;
                m_state->recordedResult.instancedDrawsEncoded += rec.Value().instancedDrawsEncoded;
                m_state->recordedResult.indexedDrawsEncoded += rec.Value().indexedDrawsEncoded;
            }
            return Result<void>::Success();
        }

    private:
        FramePassState* m_state = nullptr;
    };

    class FullFrameCapturePass final : public render::IRenderPass {
    public:
        explicit FullFrameCapturePass(FramePassState* state) noexcept : m_state(state) {}
        StringView Name() const override { return StringView("Runtime2D.PresentBlit.FullFrameCapture"); }
        render::PassSlot Slot() const override { return render::PassSlot::PresentBlit; }
        bool IsEnabled(const render::RenderContext&) const override {
            return m_state != nullptr && m_state->captureFullFrame && m_state->fullCaptureTex.IsValid() &&
                   m_state->fullCaptureView.IsValid();
        }
        render::PassFlags Flags(const render::RenderContext&) const override {
            return render::PassFlags::Readback | render::PassFlags::AllowPassMerge;
        }
        bool DescribeRenderPass(const render::RenderContext&,
                                render::RenderPassAttachmentDesc& outDesc) const override {
            if (m_state == nullptr || !m_state->fullCaptureView.IsValid()) {
                return false;
            }
            outDesc = render::RenderPassAttachmentDesc{};
            outDesc.colorAttachmentCount = 1u;
            outDesc.colorAttachments[0].view = m_state->fullCaptureView;
            outDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            outDesc.colorAttachments[0].clearValue = rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f};
            outDesc.surfaceExtent = m_state->targetExtent;
            outDesc.renderArea = rhi::Rect2D{0, 0, m_state->targetExtent.width, m_state->targetExtent.height};
            return true;
        }
        Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
            Result<void> r =
                out.Add(render::PassUsage::ColorAttachmentClear(m_state->fullCaptureTex.value, rhi::StoreOp::Store));
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::SampledTextureRead(m_state->finalTargetTex.value,
                                                                  rhi::PipelineStage::FragmentShader));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(m_state->postViewportUbo.value,
                                                          rhi::PipelineStage::VertexShader,
                                                          rhi::AccessFlags::UniformRead, 0u, sizeof(ViewportUboData)));
            }
            if (r.IsOk()) {
                r = out.Add(render::PassUsage::BufferRead(
                    m_state->postInstanceBuf.value, rhi::PipelineStage::VertexInput,
                    rhi::AccessFlags::VertexBufferRead,
                    static_cast<uint64_t>(kPostBlitOffset) * sizeof(render::Instance2D), sizeof(render::Instance2D)));
            }
            return r;
        }
        Result<void> Execute(render::RenderContext& ctx) override {
            Result<void> step = EncodePostQuadDraw(*ctx.encoder, m_state->targetExtent, m_state->quadOpaquePipeline,
                                                   m_state->fullCapBg, m_state->postFullVpBg, m_state->postInstanceBuf,
                                                   kPostBlitOffset, 1u);
            if (step.IsOk()) {
                ++m_state->recordedResult.drawCallsEncoded;
            }
            return step;
        }

    private:
        FramePassState* m_state = nullptr;
    };

    struct PostResources {
        rhi::TextureHandle blurSceneTex{};
        rhi::TextureViewHandle blurSceneView{};
        rhi::TextureHandle blurTexX{};
        rhi::TextureViewHandle blurViewX{};
        rhi::TextureHandle blurTexY{};
        rhi::TextureViewHandle blurViewY{};
        rhi::TextureHandle worldCaptureTex{};
        rhi::TextureViewHandle worldCaptureView{};
        rhi::TextureHandle fullCaptureTex{};
        rhi::TextureViewHandle fullCaptureView{};
        rhi::BufferHandle postInstanceBuf{};
        rhi::BufferHandle postViewportUbo{};
        rhi::BindGroupHandle postFullVpBg{};
        rhi::BindGroupHandle postHalfVpBg{};
        rhi::BindGroupHandle blurHSceneBg{};
        rhi::BindGroupHandle blurHFinalBg{};
        rhi::BindGroupHandle blurVBg{};
        rhi::BindGroupHandle compSceneBg{};
        rhi::BindGroupHandle compBlurBg{};
        rhi::BindGroupHandle worldCapFinalBg{};
        rhi::BindGroupHandle worldCapSceneBg{};
        rhi::BindGroupHandle fullCapFinalBg{};
        rhi::TextureViewHandle cachedColorView{};
        uint32_t allocatedWidth = 0u;
        uint32_t allocatedHeight = 0u;
        uint32_t blurWidth = 0u;
        uint32_t blurHeight = 0u;
        bool postBuffersUploaded = false;
        uint8_t postInstancesBytes[kPostInstanceCount * sizeof(render::Instance2D)]{};
        PostViewportData postVpCpu{};
        uint64_t blurResidentBytes = 0u;
        uint64_t blurPeakBytes = 0u;
        bool modalBackdropBlurEnabled = false;
        bool modalBackdropActive = false;
        bool passMergingEnabled = true;
        bool pendingWorldCapture = false;
        bool pendingFullFrameCapture = false;
        bool capturedWorldValid = false;
        bool capturedFullValid = false;
        bool capturedWorldStaleByResize = false;
        bool capturedFullStaleByResize = false;
        uint32_t capturedWorldWidth = 0u;
        uint32_t capturedWorldHeight = 0u;
        uint32_t capturedFullWidth = 0u;
        uint32_t capturedFullHeight = 0u;
        uint32_t capturedWorldGen = 0u;
        uint32_t capturedFullGen = 0u;
    };

    struct OffscreenRingBuffers {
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
        rhi::SubmissionToken inFlightToken{};
    };

    struct OffscreenTargetGpuSlot {
        bool occupied = false;
        bool retiring = false;
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        uint32_t deviceGeneration = 0u;
        uint64_t lastUsedSeq = 0u;
        OffscreenRingBuffers ring[Renderer2D::kFrameSlots]{};
        rhi::CommandBuffer commands;
        Array<render::BatchUpload2D> uploads;
        Array<uint8_t> uploadStorage;
        uint32_t preparedRing = 0u;
        bool prepared = false;
    };

    struct OffscreenBindGroupEntry {
        bool retiring = false;
        bool occupied = false;
        bool isMesh = false;
        rhi::TextureViewHandle views[4]{};
        rhi::SamplerHandle sampler{};
        rhi::BindGroupHandle group{};
        uint64_t lastUsedSeq = 0u;
    };

    struct BuiltinTargets {
        rhi::PipelineLayoutHandle quadLayout;
        rhi::PipelineLayoutHandle meshLayout;
        rhi::Format format;
        rhi::RenderPipelineHandle* outputs[10];
    };

    struct ProjectWarmupState {
        shader::ShaderLibrary* shaderLibrary = nullptr;
        shader::WarmupManifest activeWarmupManifest;
        shader::ShaderPackageManifest package;
        shader::PackageLeaseToken lease{};
        shader::WarmupPipelineIndex pipelineIndex;
        Array<String> pipelineKeyStrings;
        Array<shader::PipelineLookup> pipelineLookups;
        String cachedWarmupManifestJson;
        Array<uint8_t> cachedWarmupBundleBytes;

        explicit ProjectWarmupState(AllocatorContext alloc) noexcept
            : pipelineKeyStrings(alloc),
              pipelineLookups(alloc),
              cachedWarmupManifestJson(alloc),
              cachedWarmupBundleBytes(alloc) {}
    };

    struct PostPassSet {
        explicit PostPassSet(FramePassState* state) noexcept
            : worldCapturePass(state),
              blurHPass(state),
              blurVPass(state),
              uiBatchPass(state),
              fullCapturePass(state) {}
        WorldCapturePass worldCapturePass;
        BlurHorizontalPass blurHPass;
        BlurVerticalPass blurVPass;
        UiBatch2DPass uiBatchPass;
        FullFrameCapturePass fullCapturePass;
    };

    struct PostFrameState {
        bool modalBlurEnabled = false;
        bool blurActive = false;
        bool captureWorld = false;
        bool captureFullFrame = false;
        bool needPostPasses = false;
        bool splitWorldAndUi = false;
        uint32_t enabledPassCount = 1u;
    };

    explicit Renderer2DImpl(AllocatorContext alloc) noexcept
        : allocator(alloc),
          buildId(alloc),
          clearPass(&passState),
          batchPass(&passState),
          offscreenBgPairsScratch(alloc),
          prefixUploads(alloc),
          offscreenBindingsScratch(alloc),
          plannedUploadsScratch(alloc),
          bufferRangesScratch(alloc),
          retiredExternalViews(alloc),
          retiredSprites(alloc),
          worldSortGroupsScratch(alloc),
          worldSortLeavesScratch(alloc) {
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
    uint16_t worldCanvas = 0u;
    ViewportUboData worldProjection{};
    rhi::BindGroupHandle worldBg[Renderer2D::kFrameSlots]{};
    render::RenderPipeline renderPipeline;
    render::RenderWorld renderWorld;
    FramePassState passState{};
    ClearTargetPass clearPass;
    Batch2DPass batchPass;
    PostPassSet* postPasses = nullptr;
    render::IRenderPass* blurHPassPtr = nullptr;
    render::IRenderPass* blurVPassPtr = nullptr;
    bool passesRegistered = false;
    bool postPassesRegistered = false;
    Result<void> (*preparePostFrameFn)(Renderer2DImpl&, rhi::IDevice&, rhi::Format, uint32_t, uint32_t,
                                       rhi::TextureHandle, rhi::TextureViewHandle, rhi::TextureViewHandle,
                                       rhi::BindGroupLayoutHandle, rhi::BindGroupLayoutHandle, rhi::SamplerHandle,
                                       rhi::SamplerHandle, rhi::RenderPipelineHandle, rhi::RenderPipelineHandle,
                                       rhi::RenderPipelineHandle, Span<const render::DrawBatch2D>,
                                       PostFrameState&) noexcept = nullptr;
    Result<void> (*queuePostUploadsFn)(Renderer2DImpl&, rhi::IDevice&, uint64_t&) noexcept = nullptr;
    void (*finishPostFrameFn)(Renderer2DImpl&, uint32_t, uint32_t, uint32_t, bool,
                              const PostFrameState&) noexcept = nullptr;
    void (*destroyPostResourcesFn)(Renderer2DImpl&, rhi::IDevice*, bool, bool) noexcept = nullptr;
    Result<void> (*registerPostPassesFn)(Renderer2DImpl&) noexcept = nullptr;
    void (*shutdownPostPassesFn)(AllocatorContext, PostPassSet*) noexcept = nullptr;
    void (*destroyOffscreenGpuResourcesFn)(Renderer2DImpl&, rhi::IDevice*, bool) noexcept = nullptr;
    uint16_t screenCanvasId = 0u;
    PostResources post{};
    FramePathTelemetry lastPathTelemetry{};
    FixedArray<OffscreenTargetGpuSlot, kMaxOffscreenGpuTargets> offscreenSlots{};
    FixedArray<OffscreenBindGroupEntry, kOffscreenBindGroupCacheLimit> offscreenBgCache{};
    bool hasRetiringOffscreenGroups = false;
    bool hasRetiringAttachments = false;
    uint64_t offscreenSeq = 0u;
    Array<rhi::BindGroupHandle> offscreenBgPairsScratch;
    Array<rhi::PlannedUploadDesc> prefixUploads;
    FixedArray<rhi::PlannedSegmentDesc, kMaxOffscreenGpuTargets> prefixSegments{};
    FixedArray<rhi::TextureHandle, kMaxOffscreenGpuTargets> prefixColors{};
    FixedArray<uint32_t, kMaxOffscreenGpuTargets> prefixSlots{};
    uint32_t prefixCount = 0u;
    uint32_t submittedPrefix = 0u;
    bool submittingPrefix = false;
    uint64_t pinnedFromSeq = UINT64_MAX;
    rhi::SubmissionToken currentMainToken{};
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    bool failNextOffscreenBinding = false;
#endif
    Array<render::BatchBindings2D> offscreenBindingsScratch;
    void* runtimeHookCtx = nullptr;
    Result<void> (*runtimeOnRebound)(void* ctx, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept = nullptr;
    void (*runtimeOnLost)(void* ctx) noexcept = nullptr;
    void (*runtimeOnShutdown)(void* ctx) noexcept = nullptr;
    uint32_t graphResourceVersion = 1u;
    uint32_t graphFrameIndex = 0u;
    // Offscreen passes are encoded serially. FinishInto copies each stream
    // into its target slot before the next pass reuses the scratch storage.
    rhi::CommandEncoder offscreenEncoder{};
    rhi::CommandEncoder segEncoders[2]{};
    rhi::CommandBuffer segCmdBufs[2]{};
    Array<render::PlannedBufferUpload> plannedUploadsScratch;
    Array<rhi::BufferValidRange> bufferRangesScratch;

    // C10 BatchFrames2D (3-slot ring + bounded bind group cache).
    render::BatchFrames2D batchFrames;
    FixedArray<ExternalViewEntry, kMaxExternalViewCache> externalViews{};
    uint32_t externalViewCount = 0u;
    uint64_t nextExternalViewGen = 100u;
    Array<RetiredExternalViewEntry> retiredExternalViews;
    ExternalViewCacheStats externalViewStats{};
    uint64_t localBusyFrameRejections = 0u;
    struct ProjectTextureBatch {
        Unique<Array<ProjectTextureEntry>> next;
        bool touched[kMaxProjectTextures]{};
        size_t finalCount = 0u;
        bool rejected = false;
        bool changed = false;
    };
    Unique<ProjectTextureBatch> textureBatch;
    Array<ProjectTextureEntry>* projectTextures = nullptr;
    Result<void> (*rebuildProjectTexturesFn)(Renderer2DImpl&, rhi::IDevice&, void*,
                                             Result<void> (*)(void*, rhi::TextureHandle, uint32_t, uint32_t,
                                                              Span<const uint8_t>) noexcept) noexcept = nullptr;
    void (*destroyProjectTexturesFn)(Renderer2DImpl&, rhi::IDevice*, bool) noexcept = nullptr;
    void (*shutdownProjectTexturesFn)(AllocatorContext, Array<ProjectTextureEntry>*) noexcept = nullptr;
    rhi::TextureViewHandle (*resolveProjectTextureViewFn)(const Renderer2DImpl&, rhi::TextureHandle) noexcept = nullptr;
    Result<void> (*registerProjectTextureViewsFn)(Renderer2DImpl&) noexcept = nullptr;
    void (*seedProjectTexturesFn)(Renderer2DImpl&, rhi::IDevice&) noexcept = nullptr;
    uint64_t nextProjectTexViewGen = 1000u;
    uint64_t externalSeedScopeId = UINT64_C(0x4000000000000000);

    // C12 AssetManager + Hydration + unified sprite version/lease/retirement.
    Unique<asset::AssetManager> assetManager;
    Unique<asset::Hydration> spriteHydration;
    // AssetManager remembers the last request even if the upload fails. Only the
    // lease committed with the GPU view identifies the currently displayed version.
    uint64_t lastCpuAssetVersion = 0u;
    uint64_t failedUploadVersion = 0u;
    uint32_t failedUploadSize = 0u;
    uint64_t failedUploadDigest = 0u;
    asset::AssetHandle<asset::Texture> failedUploadHandle{};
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
    // V2 owns the parsed manifest and NVSH across device loss. Legacy callers may load v1 independently.
    ProjectWarmupState* projectWarmup = nullptr;
    Result<void> (*warmupBuiltins)(Renderer2DImpl&, rhi::IDevice&, const BuiltinTargets&) noexcept = nullptr;
    Result<void> (*rebindProjectWarmup)(Renderer2DImpl&, rhi::IDevice&) noexcept = nullptr;
    void (*shutdownProjectWarmup)(Renderer2DImpl&, bool freeState) noexcept = nullptr;
    void (*recordPipelineHit)(Renderer2DImpl&, const Renderer2D&, rhi::RenderPipelineHandle,
                              uint32_t epoch) noexcept = nullptr;
    ShaderWarmupStats warmupStats{};

    RenderGraphFaultMode faultMode = RenderGraphFaultMode::None;
    RenderGraphTelemetry lastTelemetry{};

    // Wave 11 (C10): Optional deterministic world QuantizedYSort & live BatchBreakStats.
    bool worldYSortEnabled = false;
    render::YSortRange2D worldYSortRange{};
    render::SortingDomain2D worldSortingDomain;
    Array<render::SortingGroupNode2D> worldSortGroupsScratch;
    Array<render::SortingLeafItem2D> worldSortLeavesScratch;
    render::BatchBreakStats lastBatchBreakStats{};
};

R2D_NOINLINE Result<void> Renderer2D::UploadTextureRGBA8(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                                         Span<const uint8_t> pixels) noexcept {
    if (width == 0u || height == 0u || pixels.Data() == nullptr) {
        return MakeRendererError(ErrorCode::InvalidArgument, "invalid RGBA8 texture upload arguments", 17u);
    }
    const uint64_t rowBytes64 = static_cast<uint64_t>(width) * 4u;
    const uint64_t totalBytes64 = rowBytes64 * static_cast<uint64_t>(height);
    if (totalBytes64 != static_cast<uint64_t>(pixels.Size())) {
        return MakeRendererError(ErrorCode::InvalidArgument, "RGBA8 texture pixel byte count mismatch", 17u);
    }

    const size_t rowBytes = static_cast<size_t>(rowBytes64);
    const size_t totalBytes = pixels.Size();
    m_device->Poll();

    // Chunk oversized textures (e.g. 2048x2048 = 16 MiB) into scanline-aligned bands so
    // they upload cleanly through a bounded RHI upload ring (default 4 MiB) without hitting
    // OutOfCapacity, while keeping fits-in-ring uploads strictly single-shot and WaitIdle-free.
    const size_t ringCap = m_device->GetUploadRing().CapacityBytes();
    uint32_t rowsPerBand = height;
    if (m_device->GetBackendType() != rhi::BackendType::WebGL2 && ringCap > 0u && totalBytes > ringCap) {
        if (rowBytes > ringCap) {
            return MakeRendererError(ErrorCode::OutOfCapacity, "texture scanline exceeds RHI upload ring capacity",
                                     17u);
        }
        const size_t bandBudget = (ringCap >= rowBytes * 2u) ? (ringCap / 2u) : ringCap;
        const size_t computedRows = bandBudget / rowBytes;
        rowsPerBand = computedRows == 0u ? 1u
                                         : (computedRows > height ? height : static_cast<uint32_t>(computedRows));
    }

    for (uint32_t y = 0u; y < height;) {
        const uint32_t bandRows = (height - y < rowsPerBand) ? (height - y) : rowsPerBand;
        const size_t bandOffset = static_cast<size_t>(y) * rowBytes;
        const size_t bandBytes = static_cast<size_t>(bandRows) * rowBytes;

        rhi::BufferDesc bd{};
        bd.label = R2D_LABEL("Runtime2D.TexUpload");
        bd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
        bd.memory = rhi::MemoryType::CPUToGPU;
        bd.size = bandBytes;

        rhi::BufferHandle staging{};
        Result<void> step = TakeHandle(m_device->CreateBuffer(bd), staging);
        if (step.IsErr()) {
            return step;
        }

        const Span<const uint8_t> bandPixels = pixels.Subspan(bandOffset, bandBytes);
        step = m_device->WriteBuffer(staging, 0u, bandPixels);
        if (step.IsErr() && step.Code() == ErrorCode::OutOfCapacity) {
            m_device->Poll();
            step = m_device->WriteBuffer(staging, 0u, bandPixels);
            if (step.IsErr() && step.Code() == ErrorCode::OutOfCapacity) {
                // Only stall when the bounded upload ring is physically full from earlier bands
                // or queued uploads, and account the WaitIdle honestly in m_waitIdleCalls.
                const Result<void> waited = m_device->WaitIdle();
                ++m_waitIdleCalls;
                if (waited.IsErr()) {
                    step = waited;
                } else {
                    step = m_device->WriteBuffer(staging, 0u, bandPixels);
                }
            }
        }

        if (step.IsOk()) {
            rhi::CommandEncoder enc;
            step = enc.Initialize(*m_device, m_allocator, {});
            if (step.IsOk()) {
                rhi::BufferTextureCopy copy{};
                copy.buffer = staging;
                copy.bufferOffset = 0u;
                copy.bytesPerRow = width * 4u;
                copy.rowsPerImage = bandRows;
                copy.texture = texture;
                copy.mipLevel = 0u;
                copy.arrayLayer = 0u;
                copy.origin = rhi::Origin3D{0u, y, 0u};
                copy.extent = rhi::Extent3D{width, bandRows, 1u};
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
                    }
                }
            } else {
                enc.Abort();
            }
        }

        // DeviceBase defers staging buffer destruction behind m_lastSubmittedToken automatically;
        // no implicit WaitIdle() is issued on normal fits-in-ring uploads (DEF-35-03).
        Result<void> destroyed = m_device->DestroyBuffer(staging);
        if (destroyed.IsErr() && destroyed.Code() == ErrorCode::OutOfCapacity) {
            m_device->Poll();
            destroyed = m_device->DestroyBuffer(staging);
            if (destroyed.IsErr() && destroyed.Code() == ErrorCode::OutOfCapacity && rowsPerBand < height) {
                (void)m_device->WaitIdle();
                ++m_waitIdleCalls;
                destroyed = m_device->DestroyBuffer(staging);
            }
        }
        m_device->Poll();
        if (step.IsErr()) {
            return step;
        }
        if (destroyed.IsErr()) {
            return destroyed;
        }
        y += bandRows;
    }

    return Result<void>::Success();
}

R2D_NOINLINE Result<void> Renderer2D::CreateOffscreenTargetHandles(uint32_t width, uint32_t height,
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
    td.label = R2D_LABEL("Runtime2D.ColorTarget");
    td.hasOptimizedClearColor = true;
    td.optimizedClearColor = kMainClearColor;
    td.dimension = rhi::TextureDimension::Dim2D;
    td.format = m_colorFormat;
    td.extent = rhi::Extent3D{width, height, 1u};
    td.mipLevels = 1u;
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;

    Result<void> step = TakeHandle(m_device->CreateTexture(td), outTex);
    if (step.IsOk()) {
        rhi::TextureViewDesc tvd{};
        tvd.label = R2D_LABEL("Runtime2D.ColorTargetView");
        step = TakeHandle(m_device->CreateTextureView(outTex, tvd), outView);
    }
    if (step.IsErr()) {
        if (outTex.IsValid()) {
            (void)m_device->RetireOffscreenTexture(outTex, outView);
            outView = {};
            outTex = {};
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
    // Unlike a world attachment, the renderer owns both handles of ColorTarget.
    if (m_device && !m_device->IsLost() && m_colorTex.IsValid()) {
        (void)m_device->RetireOffscreenTexture(m_colorTex, m_colorView);
    }
    m_colorView = {};
    m_colorTex = {};
}

R2D_NOINLINE Result<void> Renderer2D::EnsureSlotBuffer(rhi::BufferHandle& buf, size_t& capBytes, size_t neededBytes,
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
    bd.label = label != nullptr ? StringView(label) : StringView{};
    bd.usage = usage | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::CPUToGPU;
    bd.size = static_cast<uint64_t>(nextCap);
    Result<void> step = TakeHandle(m_device->CreateBuffer(bd), buf);
    if (step.IsOk()) {
        capBytes = nextCap;
    }
    return step;
}

void Renderer2D::BindWorldProjection(uint16_t canvas, const Mat3& toScreen) noexcept {
    // Copy the same visual transform used for visibility at extraction. Presentation
    // may happen later, so no pointer into the live camera survives this call.
    const float sx = 2.0f / static_cast<float>(m_width);
    const float sy = -2.0f / static_cast<float>(m_height);
    const ViewportUboData next{{sx * toScreen.m[0][0], sx * toScreen.m[0][1], sx * toScreen.m[0][2] - 1.0f, 0.0f},
                               {sy * toScreen.m[1][0], sy * toScreen.m[1][1], sy * toScreen.m[1][2] + 1.0f, 0.0f}};
    if (m_impl->worldCanvas != canvas ||
        memcmp(&next, &m_impl->worldProjection, sizeof(next)) != 0) {
        m_impl->worldCanvas = canvas;
        m_impl->worldProjection = next;
        for (FrameBuffers& slot : m_slots) {
            slot.uboDirty = true;
        }
    }
}

namespace {

[[nodiscard]] R2D_NOINLINE Result<void> CreateQuadSingleTexBgInternal(
    rhi::IDevice& device, rhi::BindGroupLayoutHandle quadTexBgl, rhi::TextureViewHandle view,
    rhi::TextureViewHandle fallbackWhiteView, rhi::SamplerHandle sampler, const char* label,
    rhi::BindGroupHandle& outBg) noexcept {
    const rhi::TextureViewHandle v0 = view.IsValid() ? view : fallbackWhiteView;
    const rhi::BindGroupEntry entries[8] = {
        {0u, rhi::BindGroupResource::FromTextureView(v0)},
        {1u, rhi::BindGroupResource::FromTextureView(v0)},
        {2u, rhi::BindGroupResource::FromTextureView(v0)},
        {3u, rhi::BindGroupResource::FromTextureView(v0)},
        {4u, rhi::BindGroupResource::FromSampler(sampler)},
        {5u, rhi::BindGroupResource::FromSampler(sampler)},
        {6u, rhi::BindGroupResource::FromSampler(sampler)},
        {7u, rhi::BindGroupResource::FromSampler(sampler)},
    };
    return TakeHandle(device.CreateBindGroup({label != nullptr ? StringView(label) : StringView{}, quadTexBgl,
                                              Span<const rhi::BindGroupEntry>(entries, 8u)}),
                      outBg);
}

[[nodiscard]] R2D_NOINLINE Result<void> CreateRenderTargetTexInternal(
    rhi::IDevice& device, rhi::Format format, uint32_t width, uint32_t height, rhi::TextureUsage usage,
    const char* label, rhi::TextureHandle& outTex, rhi::TextureViewHandle& outView) noexcept {
    outTex = rhi::TextureHandle{};
    outView = rhi::TextureViewHandle{};
    rhi::TextureDesc td{};
    td.label = label != nullptr ? StringView(label) : StringView{};
    td.dimension = rhi::TextureDimension::Dim2D;
    td.format = format;
    td.extent = rhi::Extent3D{width, height, 1u};
    td.mipLevels = 1u;
    td.usage = usage;
    Result<void> step = TakeHandle(device.CreateTexture(td), outTex);
    if (step.IsOk()) {
        rhi::TextureViewDesc tvd{};
        tvd.label = label != nullptr ? StringView(label) : StringView{};
        step = TakeHandle(device.CreateTextureView(outTex, tvd), outView);
    }
    if (step.IsErr()) {
        if (outView.IsValid()) {
            (void)device.DestroyTextureView(outView);
            outView = {};
        }
        if (outTex.IsValid()) {
            (void)device.DestroyTexture(outTex);
            outTex = {};
        }
    }
    return step;
}

R2D_NOINLINE void DestroyPostResourcesInternal(Renderer2DImpl& impl, rhi::IDevice* device, bool liveDevice,
                                               bool clearPeak) noexcept {
    Renderer2DImpl::PostResources& p = impl.post;
    if (impl.renderPipeline.IsInitialized()) {
        const rhi::TextureHandle txs[5] = {p.blurSceneTex, p.blurTexX, p.blurTexY, p.worldCaptureTex, p.fullCaptureTex};
        for (uint32_t i = 0u; i < 5u; ++i) {
            if (txs[i].IsValid()) {
                (void)impl.renderPipeline.StateTracker().UnregisterTexture(txs[i].value);
            }
        }
        if (p.postInstanceBuf.IsValid()) {
            (void)impl.renderPipeline.StateTracker().UnregisterBuffer(p.postInstanceBuf.value);
        }
        if (p.postViewportUbo.IsValid()) {
            (void)impl.renderPipeline.StateTracker().UnregisterBuffer(p.postViewportUbo.value);
        }
    }
    rhi::BindGroupHandle* bgs[10] = {&p.postFullVpBg,    &p.postHalfVpBg,    &p.blurHSceneBg, &p.blurHFinalBg,
                                     &p.blurVBg,         &p.compSceneBg,     &p.compBlurBg,   &p.worldCapFinalBg,
                                     &p.worldCapSceneBg, &p.fullCapFinalBg};
    for (auto* bg : bgs) {
        if (liveDevice && device != nullptr && bg->IsValid()) {
            (void)device->DestroyBindGroup(*bg);
        }
        *bg = {};
    }
    rhi::BufferHandle* bufs[2] = {&p.postInstanceBuf, &p.postViewportUbo};
    for (auto* buf : bufs) {
        if (liveDevice && device != nullptr && buf->IsValid()) {
            (void)device->DestroyBuffer(*buf);
        }
        *buf = {};
    }
    rhi::TextureViewHandle* views[5] = {&p.fullCaptureView, &p.worldCaptureView, &p.blurViewY, &p.blurViewX,
                                        &p.blurSceneView};
    rhi::TextureHandle* texs[5] = {&p.fullCaptureTex, &p.worldCaptureTex, &p.blurTexY, &p.blurTexX, &p.blurSceneTex};
    for (uint32_t i = 0u; i < 5u; ++i) {
        if (liveDevice && device != nullptr) {
            if (views[i]->IsValid()) {
                (void)device->DestroyTextureView(*views[i]);
            }
            if (texs[i]->IsValid()) {
                (void)device->DestroyTexture(*texs[i]);
            }
        }
        *views[i] = {};
        *texs[i] = {};
    }
    p.cachedColorView = {};
    p.allocatedWidth = 0u;
    p.allocatedHeight = 0u;
    p.blurWidth = 0u;
    p.blurHeight = 0u;
    p.postBuffersUploaded = false;
    p.blurResidentBytes = 0u;
    if (clearPeak) {
        p.blurPeakBytes = 0u;
    }
    p.capturedWorldValid = false;
    p.capturedFullValid = false;
    p.capturedWorldWidth = 0u;
    p.capturedWorldHeight = 0u;
    p.capturedFullWidth = 0u;
    p.capturedFullHeight = 0u;
}

// A full deletion queue leaves the group live. Keep its slot and views until
// a later poll makes room. This also protects the retiring parent texture.
void RetireOffscreenGroup(Renderer2DImpl& impl, rhi::IDevice& device,
                          Renderer2DImpl::OffscreenBindGroupEntry& entry) noexcept {
    if (entry.group.IsValid() && device.DestroyBindGroup(entry.group).IsErr()) {
        entry.retiring = true;
        impl.hasRetiringOffscreenGroups = true;
        return;
    }
    entry = {};
}

void RetryOffscreenGroups(Renderer2DImpl& impl, rhi::IDevice& device) noexcept {
    if (!impl.hasRetiringOffscreenGroups) return;
    impl.hasRetiringOffscreenGroups = false;
    for (uint32_t i = 0u; i < kOffscreenBindGroupCacheLimit; ++i) {
        auto& entry = impl.offscreenBgCache[i];
        if (entry.retiring) RetireOffscreenGroup(impl, device, entry);
    }
}

R2D_NOINLINE void DestroyOffscreenGpuResourcesInternal(Renderer2DImpl& impl, rhi::IDevice* device,
                                                       bool liveDevice) noexcept {
    for (uint32_t i = 0u; i < kOffscreenBindGroupCacheLimit; ++i) {
        Renderer2DImpl::OffscreenBindGroupEntry& e = impl.offscreenBgCache[i];
        if (liveDevice && device != nullptr && e.group.IsValid()) {
            (void)device->DestroyBindGroup(e.group);
        }
        e = Renderer2DImpl::OffscreenBindGroupEntry{};
    }
    for (uint32_t t = 0u; t < kMaxOffscreenGpuTargets; ++t) {
        Renderer2DImpl::OffscreenTargetGpuSlot& slot = impl.offscreenSlots[t];
        for (uint32_t r = 0u; r < Renderer2D::kFrameSlots; ++r) {
            Renderer2DImpl::OffscreenRingBuffers& rb = slot.ring[r];
            if (liveDevice && device != nullptr) {
                if (rb.viewportBg.IsValid()) {
                    (void)device->DestroyBindGroup(rb.viewportBg);
                }
                const rhi::BufferHandle bufs[5] = {rb.viewportUbo, rb.instanceBuf, rb.meshVertBuf, rb.meshIdx16Buf,
                                                   rb.meshIdx32Buf};
                for (uint32_t b = 0u; b < 5u; ++b) {
                    if (bufs[b].IsValid()) {
                        (void)device->DestroyBuffer(bufs[b]);
                    }
                }
            }
            rb = Renderer2DImpl::OffscreenRingBuffers{};
        }
        if (liveDevice && device != nullptr && slot.view.IsValid()) {
            (void)device->DestroyTextureView(slot.view);
        }
        slot = Renderer2DImpl::OffscreenTargetGpuSlot{};
    }
}

R2D_NOINLINE void BuildPostCpuGeometryInternal(Renderer2DImpl::PostResources& p, uint32_t fullW, uint32_t fullH,
                                               uint32_t blurW, uint32_t blurH, bool flipFboV) noexcept {
    const float fW = static_cast<float>(fullW);
    const float fH = static_cast<float>(fullH);
    const float bW = static_cast<float>(blurW);
    const float bH = static_cast<float>(blurH);
    const float flipFlag = flipFboV ? 1.0f : 0.0f;

    p.postVpCpu = PostViewportData{};
    p.postVpCpu.full = {{2.0f / fW, 0.0f, -1.0f, flipFlag}, {0.0f, -2.0f / fH, 1.0f, 0.0f}};
    p.postVpCpu.half = {{2.0f / bW, 0.0f, -1.0f, flipFlag}, {0.0f, -2.0f / bH, 1.0f, 0.0f}};

    // 5-tap separable Gaussian weights summing strictly to 255 for exact energy conservation under Additive SrcAlpha.
    const uint8_t weights[5] = {31u, 56u, 81u, 56u, 31u};
    const float tapOffsets[5] = {-2.5f, -1.25f, 0.0f, 1.25f, 2.5f};
    const float du = 1.0f / fW;
    const float dv = 1.0f / bH;

    render::Instance2D inst[kPostInstanceCount]{};
    for (uint32_t i = 0u; i < 5u; ++i) {
        render::Instance2D& h = inst[kPostBlurHOffset + i];
        h = render::Instance2D{};
        h.x = bW * 0.5f;
        h.y = bH * 0.5f;
        h.sx = bW;
        h.sy = bH;
        h.colorRGBA = PackAbgr(255u, 255u, 255u, weights[i]);
        h.packedFlags = 0u;
        const float offU = tapOffsets[i] * du;
        h.u0 = offU;
        h.v0 = 0.0f;
        h.u1 = 1.0f + offU;
        h.v1 = 1.0f;

        render::Instance2D& v = inst[kPostBlurVOffset + i];
        v = render::Instance2D{};
        v.x = bW * 0.5f;
        v.y = bH * 0.5f;
        v.sx = bW;
        v.sy = bH;
        v.colorRGBA = PackAbgr(255u, 255u, 255u, weights[i]);
        v.packedFlags = 0u;
        const float offV = tapOffsets[i] * dv;
        v.u0 = 0.0f;
        v.v0 = offV;
        v.u1 = 1.0f;
        v.v1 = 1.0f + offV;
    }

    // Composite scene opaque quad + blurred modal backdrop scrim quad.
    render::Instance2D& compScene = inst[kPostCompSceneOffset];
    compScene = render::Instance2D{};
    compScene.x = fW * 0.5f;
    compScene.y = fH * 0.5f;
    compScene.sx = fW;
    compScene.sy = fH;
    compScene.colorRGBA = PackAbgr(255u, 255u, 255u, 255u);
    compScene.packedFlags = 0u;
    compScene.u0 = 0.0f;
    compScene.v0 = 0.0f;
    compScene.u1 = 1.0f;
    compScene.v1 = 1.0f;

    render::Instance2D& compBlur = inst[kPostCompBlurOffset];
    compBlur = render::Instance2D{};
    compBlur.x = fW * 0.5f;
    compBlur.y = fH * 0.5f;
    compBlur.sx = fW;
    compBlur.sy = fH;
    // Modal backdrop scrim: 88% blurred scene with gentle cool modal dimming.
    compBlur.colorRGBA = PackAbgr(214u, 220u, 232u, 224u);
    compBlur.packedFlags = 0u;
    compBlur.u0 = 0.0f;
    compBlur.v0 = 0.0f;
    compBlur.u1 = 1.0f;
    compBlur.v1 = 1.0f;

    // Fullscreen capture blit quad (exact 1:1 opaque copy).
    render::Instance2D& blit = inst[kPostBlitOffset];
    blit = render::Instance2D{};
    blit.x = fW * 0.5f;
    blit.y = fH * 0.5f;
    blit.sx = fW;
    blit.sy = fH;
    blit.colorRGBA = PackAbgr(255u, 255u, 255u, 255u);
    blit.packedFlags = 0u;
    blit.u0 = 0.0f;
    blit.v0 = 0.0f;
    blit.u1 = 1.0f;
    blit.v1 = 1.0f;

    memcpy(p.postInstancesBytes, inst, sizeof(inst));
}

[[nodiscard]] R2D_NOINLINE Result<void> EnsurePostResourcesInternal(
    Renderer2DImpl& impl, rhi::IDevice& device, rhi::Format colorFormat, uint32_t width, uint32_t height,
    rhi::TextureViewHandle finalColorView, rhi::TextureViewHandle whiteView, rhi::BindGroupLayoutHandle quadTexBgl,
    rhi::BindGroupLayoutHandle viewportBgl, rhi::SamplerHandle nearestSampler, rhi::SamplerHandle linearSampler,
    bool needBlur, bool needWorldCap, bool needFullCap) noexcept {
    Renderer2DImpl::PostResources& p = impl.post;
    if (!needBlur && !needWorldCap && !needFullCap) {
        return Result<void>::Success();
    }
    const uint32_t blurW = width > 1u ? (width / 2u) : 1u;
    const uint32_t blurH = height > 1u ? (height / 2u) : 1u;
    if (p.allocatedWidth != 0u && (p.allocatedWidth != width || p.allocatedHeight != height)) {
        DestroyPostResourcesInternal(impl, &device, true, false);
    }
    p.allocatedWidth = width;
    p.allocatedHeight = height;
    p.blurWidth = blurW;
    p.blurHeight = blurH;

    Result<void> step = Result<void>::Success();
    if (!p.postInstanceBuf.IsValid()) {
        rhi::BufferDesc ibd{};
        ibd.label = R2D_LABEL("Runtime2D.PostInstances");
        ibd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        ibd.memory = rhi::MemoryType::CPUToGPU;
        ibd.size = static_cast<uint64_t>(kPostInstanceCount) * sizeof(render::Instance2D);
        step = TakeHandle(device.CreateBuffer(ibd), p.postInstanceBuf);
        p.postBuffersUploaded = false;
    }
    if (step.IsOk() && !p.postViewportUbo.IsValid()) {
        rhi::BufferDesc ubd{};
        ubd.label = R2D_LABEL("Runtime2D.PostViewportUBO");
        ubd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
        ubd.memory = rhi::MemoryType::CPUToGPU;
        ubd.size = sizeof(PostViewportData);
        step = TakeHandle(device.CreateBuffer(ubd), p.postViewportUbo);
        p.postBuffersUploaded = false;
    }
    if (step.IsOk() && !p.postFullVpBg.IsValid()) {
        const rhi::BindGroupEntry e{0u, rhi::BindGroupResource::FromBuffer(p.postViewportUbo, 0u,
                                                                           sizeof(ViewportUboData))};
        step = TakeHandle(device.CreateBindGroup({R2D_LABEL("Runtime2D.PostFullVP"), viewportBgl,
                                                  Span<const rhi::BindGroupEntry>(&e, 1u)}),
                          p.postFullVpBg);
    }
    if (step.IsOk() && !p.postHalfVpBg.IsValid()) {
        const rhi::BindGroupEntry e{0u, rhi::BindGroupResource::FromBuffer(
            p.postViewportUbo, offsetof(PostViewportData, half), sizeof(ViewportUboData))};
        step = TakeHandle(device.CreateBindGroup({R2D_LABEL("Runtime2D.PostHalfVP"), viewportBgl,
                                                  Span<const rhi::BindGroupEntry>(&e, 1u)}),
                          p.postHalfVpBg);
    }

    if (step.IsOk() && needBlur && !p.blurSceneTex.IsValid()) {
        step = CreateRenderTargetTexInternal(
            device, colorFormat, width, height,
            rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc,
            R2D_CSTR("Runtime2D.BlurScene"), p.blurSceneTex, p.blurSceneView);
        if (step.IsOk()) {
            step = CreateRenderTargetTexInternal(device, colorFormat, blurW, blurH,
                                                 rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                                                 R2D_CSTR("Runtime2D.BlurX"), p.blurTexX, p.blurViewX);
        }
        if (step.IsOk()) {
            step = CreateRenderTargetTexInternal(device, colorFormat, blurW, blurH,
                                                 rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                                                 R2D_CSTR("Runtime2D.BlurY"), p.blurTexY, p.blurViewY);
        }
        if (step.IsOk()) {
            step = CreateQuadSingleTexBgInternal(device, quadTexBgl, p.blurSceneView, whiteView, linearSampler,
                                                 R2D_CSTR("Runtime2D.BlurHSceneBG"), p.blurHSceneBg);
        }
        if (step.IsOk()) {
            step = CreateQuadSingleTexBgInternal(device, quadTexBgl, p.blurViewX, whiteView, linearSampler,
                                                 R2D_CSTR("Runtime2D.BlurVBG"), p.blurVBg);
        }
        if (step.IsOk()) {
            step = CreateQuadSingleTexBgInternal(device, quadTexBgl, p.blurSceneView, whiteView, nearestSampler,
                                                 R2D_CSTR("Runtime2D.CompSceneBG"), p.compSceneBg);
        }
        if (step.IsOk()) {
            step = CreateQuadSingleTexBgInternal(device, quadTexBgl, p.blurViewY, whiteView, linearSampler,
                                                 R2D_CSTR("Runtime2D.CompBlurBG"), p.compBlurBg);
        }
        if (step.IsOk()) {
            step = CreateQuadSingleTexBgInternal(device, quadTexBgl, p.blurSceneView, whiteView, nearestSampler,
                                                 R2D_CSTR("Runtime2D.WorldCapSceneBG"), p.worldCapSceneBg);
        }
        if (step.IsOk()) {
            const uint64_t sceneBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u;
            const uint64_t halfBytes = static_cast<uint64_t>(blurW) * static_cast<uint64_t>(blurH) * 4u;
            p.blurResidentBytes = sceneBytes + halfBytes * 2u;
            if (p.blurResidentBytes > p.blurPeakBytes) {
                p.blurPeakBytes = p.blurResidentBytes;
            }
            ++impl.graphResourceVersion;
        }
    }

    if (step.IsOk() && needWorldCap && !p.worldCaptureTex.IsValid()) {
        step = CreateRenderTargetTexInternal(device, colorFormat, width, height,
                                             rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc,
                                             R2D_CSTR("Runtime2D.WorldCapture"), p.worldCaptureTex, p.worldCaptureView);
        if (step.IsOk()) {
            ++impl.graphResourceVersion;
        }
    }
    if (step.IsOk() && needFullCap && !p.fullCaptureTex.IsValid()) {
        step = CreateRenderTargetTexInternal(device, colorFormat, width, height,
                                             rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc,
                                             R2D_CSTR("Runtime2D.FullCapture"), p.fullCaptureTex, p.fullCaptureView);
        if (step.IsOk()) {
            ++impl.graphResourceVersion;
        }
    }

    // BindGroups sampling finalColorView (rebuilt whenever finalColorView changes).
    if (step.IsOk() && finalColorView.IsValid() && p.cachedColorView != finalColorView) {
        rhi::BindGroupHandle* colorBgs[3] = {&p.blurHFinalBg, &p.worldCapFinalBg, &p.fullCapFinalBg};
        for (auto* bg : colorBgs) {
            if (bg->IsValid()) {
                (void)device.DestroyBindGroup(*bg);
                *bg = {};
            }
        }
        const Result<rhi::TextureHandle> finalTexRes = device.GetTextureViewTexture(finalColorView);
        bool canSampleFinal = false;
        if (finalTexRes.IsOk()) {
            const Result<rhi::NormalizedTextureDesc> td = device.GetTextureDesc(finalTexRes.Value());
            if (td.IsOk()) {
                canSampleFinal = (static_cast<uint32_t>(td.Value().usage) &
                                  static_cast<uint32_t>(rhi::TextureUsage::Sampled)) != 0u;
            }
        }
        if (canSampleFinal) {
            step = CreateQuadSingleTexBgInternal(device, quadTexBgl, finalColorView, whiteView, linearSampler,
                                                 R2D_CSTR("Runtime2D.BlurHFinalBG"), p.blurHFinalBg);
            if (step.IsOk()) {
                step = CreateQuadSingleTexBgInternal(device, quadTexBgl, finalColorView, whiteView, nearestSampler,
                                                     R2D_CSTR("Runtime2D.WorldCapFinalBG"), p.worldCapFinalBg);
            }
            if (step.IsOk()) {
                step = CreateQuadSingleTexBgInternal(device, quadTexBgl, finalColorView, whiteView, nearestSampler,
                                                     R2D_CSTR("Runtime2D.FullCapFinalBG"), p.fullCapFinalBg);
            }
            if (step.IsOk()) {
                p.cachedColorView = finalColorView;
            }
        } else if (needWorldCap || needFullCap || needBlur) {
            step = Result<void>::Failure(MakeRendererError(
                ErrorCode::UnsupportedPlatform, "target color view lacks TextureUsage::Sampled for post/capture", 71u));
        }
    }

    if (step.IsOk() && !p.postBuffersUploaded) {
        BuildPostCpuGeometryInternal(p, width, height, blurW, blurH, BackendUsesBottomLeftFbo(device.GetBackendType()));
    }
    return step;
}

[[nodiscard]] R2D_NOINLINE Result<void> RegisterPostPassesInternal(Renderer2DImpl& impl) noexcept {
    if (impl.postPassesRegistered || impl.postPasses == nullptr || !impl.renderPipeline.IsInitialized()) {
        return Result<void>::Success();
    }
    render::IRenderPass* passes[5] = {&impl.postPasses->worldCapturePass, &impl.postPasses->blurHPass,
                                      &impl.postPasses->blurVPass, &impl.postPasses->uiBatchPass,
                                      &impl.postPasses->fullCapturePass};
    Result<void> step = Result<void>::Success();
    for (uint32_t pi = 0u; pi < 5u && step.IsOk(); ++pi) {
        step = impl.renderPipeline.RegisterPass(passes[pi]);
    }
    if (step.IsOk()) {
        impl.postPassesRegistered = true;
        impl.renderPipeline.InvalidatePlanCache();
    }
    return step;
}

R2D_NOINLINE void ShutdownPostPassesInternal(AllocatorContext alloc, Renderer2DImpl::PostPassSet* passes) noexcept {
    if (passes == nullptr) {
        return;
    }
    passes->~PostPassSet();
    if (alloc.IsValid()) {
        alloc.deallocate(alloc.state, passes, sizeof(Renderer2DImpl::PostPassSet), alignof(Renderer2DImpl::PostPassSet));
    }
}

[[nodiscard]] R2D_NOINLINE Result<void> PreparePostFrameInternal(
    Renderer2DImpl& impl, rhi::IDevice& device, rhi::Format colorFormat, uint32_t width, uint32_t height,
    rhi::TextureHandle targetTex, rhi::TextureViewHandle targetView, rhi::TextureViewHandle whiteView,
    rhi::BindGroupLayoutHandle quadTexBgl, rhi::BindGroupLayoutHandle viewportBgl, rhi::SamplerHandle nearestSampler,
    rhi::SamplerHandle linearSampler, rhi::RenderPipelineHandle quadOpaquePipeline,
    rhi::RenderPipelineHandle quadAlphaPipeline, rhi::RenderPipelineHandle quadAdditivePipeline,
    Span<const render::DrawBatch2D> batches, Renderer2DImpl::PostFrameState& out) noexcept {
    out.modalBlurEnabled = impl.post.modalBackdropBlurEnabled;
    out.blurActive = out.modalBlurEnabled && impl.post.modalBackdropActive;
    out.captureWorld = impl.post.pendingWorldCapture;
    out.captureFullFrame = impl.post.pendingFullFrameCapture;
    out.needPostPasses = out.modalBlurEnabled || out.captureWorld || out.captureFullFrame;
    out.splitWorldAndUi = out.needPostPasses;

    size_t worldBatchEnd = batches.Size();
    if (out.splitWorldAndUi) {
        for (size_t i = 0u; i < batches.Size(); ++i) {
            const render::DrawBatch2D& b = batches[i];
            const bool isUiBatch = (impl.screenCanvasId != 0u && b.key.canvasId == impl.screenCanvasId) ||
                                   (b.canvasOrder >= render::kScreenCanvasDefaultOrder);
            if (isUiBatch) {
                worldBatchEnd = i;
                break;
            }
        }
    }

    if (out.needPostPasses) {
        Result<void> step = EnsurePostResourcesInternal(
            impl, device, colorFormat, width, height, targetView, whiteView, quadTexBgl, viewportBgl, nearestSampler,
            linearSampler, out.modalBlurEnabled, out.captureWorld, out.captureFullFrame);
        if (step.IsErr()) {
            return step;
        }
    }

    const Renderer2DImpl::PostResources& pr = impl.post;
    impl.passState.worldTargetTex = out.blurActive ? pr.blurSceneTex : targetTex;
    impl.passState.worldTargetView = out.blurActive ? pr.blurSceneView : targetView;
    impl.passState.blurExtent =
        rhi::Extent2D{pr.blurWidth > 0u ? pr.blurWidth : 1u, pr.blurHeight > 0u ? pr.blurHeight : 1u};
    impl.passState.worldBatchEnd = out.splitWorldAndUi ? worldBatchEnd : batches.Size();
    impl.passState.uiBatchBegin = out.splitWorldAndUi ? worldBatchEnd : batches.Size();
    impl.passState.uiBatchEnd = batches.Size();
    impl.passState.splitWorldAndUi = out.splitWorldAndUi;
    impl.passState.modalBackdropBlurEnabled = out.modalBlurEnabled;
    impl.passState.blurActive = out.blurActive;
    impl.passState.captureWorld = out.captureWorld;
    impl.passState.captureFullFrame = out.captureFullFrame;
    impl.passState.blurSceneTex = pr.blurSceneTex;
    impl.passState.blurSceneView = pr.blurSceneView;
    impl.passState.blurTexX = pr.blurTexX;
    impl.passState.blurViewX = pr.blurViewX;
    impl.passState.blurTexY = pr.blurTexY;
    impl.passState.blurViewY = pr.blurViewY;
    impl.passState.worldCaptureTex = pr.worldCaptureTex;
    impl.passState.worldCaptureView = pr.worldCaptureView;
    impl.passState.fullCaptureTex = pr.fullCaptureTex;
    impl.passState.fullCaptureView = pr.fullCaptureView;
    impl.passState.postInstanceBuf = pr.postInstanceBuf;
    impl.passState.postViewportUbo = pr.postViewportUbo;
    impl.passState.postFullVpBg = pr.postFullVpBg;
    impl.passState.postHalfVpBg = pr.postHalfVpBg;
    impl.passState.blurHBg = out.blurActive ? pr.blurHSceneBg : pr.blurHFinalBg;
    impl.passState.blurVBg = pr.blurVBg;
    impl.passState.compSceneBg = pr.compSceneBg;
    impl.passState.compBlurBg = pr.compBlurBg;
    impl.passState.worldCapBg = out.blurActive ? pr.worldCapSceneBg : pr.worldCapFinalBg;
    impl.passState.fullCapBg = pr.fullCapFinalBg;
    impl.passState.quadOpaquePipeline = quadOpaquePipeline;
    impl.passState.quadAlphaPipeline = quadAlphaPipeline;
    impl.passState.quadAdditivePipeline = quadAdditivePipeline;

    uint32_t enabledPassCount = 1u;
    if (impl.passState.worldBatchEnd > impl.passState.worldBatchBegin) {
        ++enabledPassCount;
    }
    if (out.captureWorld) {
        ++enabledPassCount;
    }
    if (out.modalBlurEnabled) {
        enabledPassCount += 2u;
    }
    if (out.splitWorldAndUi && (out.blurActive || impl.passState.uiBatchEnd > impl.passState.uiBatchBegin)) {
        ++enabledPassCount;
    }
    if (out.captureFullFrame) {
        ++enabledPassCount;
    }
    out.enabledPassCount = enabledPassCount;
    return Result<void>::Success();
}

R2D_NOINLINE void SeedBufferInTracker(Renderer2DImpl& impl, rhi::IDevice& device, rhi::BufferHandle buf) noexcept;

[[nodiscard]] R2D_NOINLINE Result<void> QueuePostUploadsInternal(Renderer2DImpl& impl, rhi::IDevice& device,
                                                                 uint64_t& plannedUploadTotalBytes) noexcept {
    if (!impl.post.postBuffersUploaded) {
        if (!impl.plannedUploadsScratch.Reserve(impl.plannedUploadsScratch.Size() + 2u)) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfMemory, "planned upload scratch allocation failed", 63u));
        }
        render::PlannedBufferUpload puVp{};
        puVp.buffer = impl.post.postViewportUbo;
        puVp.offset = 0u;
        puVp.bytes = Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(&impl.post.postVpCpu),
                                         sizeof(PostViewportData));
        puVp.segmentIndex = 0u;
        puVp.beforePassIndex = 0u;
        puVp.exclusiveToPass = false;
        puVp.dynamicSize = false;
        (void)impl.plannedUploadsScratch.TryPushBack(puVp);
        plannedUploadTotalBytes += sizeof(PostViewportData);

        render::PlannedBufferUpload puInst{};
        puInst.buffer = impl.post.postInstanceBuf;
        puInst.offset = 0u;
        puInst.bytes = Span<const rhi::u8>(impl.post.postInstancesBytes, sizeof(impl.post.postInstancesBytes));
        puInst.segmentIndex = 0u;
        puInst.beforePassIndex = 0u;
        puInst.exclusiveToPass = false;
        puInst.dynamicSize = false;
        (void)impl.plannedUploadsScratch.TryPushBack(puInst);
        plannedUploadTotalBytes += sizeof(impl.post.postInstancesBytes);
    } else {
        SeedBufferInTracker(impl, device, impl.post.postViewportUbo);
        SeedBufferInTracker(impl, device, impl.post.postInstanceBuf);
    }
    return Result<void>::Success();
}

R2D_NOINLINE void FinishPostFrameInternal(Renderer2DImpl& impl, uint32_t width, uint32_t height, uint32_t devGen,
                                          bool succeeded, const Renderer2DImpl::PostFrameState& postFrame) noexcept {
    if (succeeded) {
        if (postFrame.needPostPasses) {
            impl.post.postBuffersUploaded = true;
        }
        if (postFrame.captureWorld) {
            impl.post.pendingWorldCapture = false;
            impl.post.capturedWorldValid = true;
            impl.post.capturedWorldStaleByResize = false;
            impl.post.capturedWorldWidth = width;
            impl.post.capturedWorldHeight = height;
            impl.post.capturedWorldGen = devGen;
        }
        if (postFrame.captureFullFrame) {
            impl.post.pendingFullFrameCapture = false;
            impl.post.capturedFullValid = true;
            impl.post.capturedFullStaleByResize = false;
            impl.post.capturedFullWidth = width;
            impl.post.capturedFullHeight = height;
            impl.post.capturedFullGen = devGen;
        }
    }
    FramePathTelemetry& fpt = impl.lastPathTelemetry;
    const Span<const render::CompiledPassInfo> compiled = impl.renderPipeline.CompiledPasses();
    for (size_t ci = 0u; ci < compiled.Size(); ++ci) {
        const render::CompiledPassInfo& cp = compiled[ci];
        if (impl.blurHPassPtr != nullptr && (cp.pass == impl.blurHPassPtr || cp.pass == impl.blurVPassPtr)) {
            if (cp.culled) {
                ++fpt.blurPassesCulled;
            } else if (succeeded) {
                ++fpt.blurPassesExecuted;
            }
        }
    }
    fpt.modalBackdropBlurEnabled = postFrame.modalBlurEnabled;
    fpt.modalBackdropBlurActive = postFrame.blurActive;
    fpt.worldCaptureExecuted = succeeded && postFrame.captureWorld;
    fpt.fullFrameCaptureExecuted = succeeded && postFrame.captureFullFrame;
    fpt.blurResidentBytes = impl.post.blurResidentBytes;
    fpt.blurPeakBytes = impl.post.blurPeakBytes;
}

R2D_NOINLINE void InstallPostHooksInternal(Renderer2DImpl& impl) noexcept {
    if (impl.postPasses == nullptr) {
        if (!impl.allocator.IsValid()) {
            return;
        }
        void* mem = impl.allocator.allocate(impl.allocator.state, sizeof(Renderer2DImpl::PostPassSet),
                                            alignof(Renderer2DImpl::PostPassSet));
        if (mem == nullptr) {
            return;
        }
        impl.postPasses = new (mem) Renderer2DImpl::PostPassSet(&impl.passState);
        impl.blurHPassPtr = &impl.postPasses->blurHPass;
        impl.blurVPassPtr = &impl.postPasses->blurVPass;
    }
    impl.preparePostFrameFn = &PreparePostFrameInternal;
    impl.queuePostUploadsFn = &QueuePostUploadsInternal;
    impl.finishPostFrameFn = &FinishPostFrameInternal;
    impl.destroyPostResourcesFn = &DestroyPostResourcesInternal;
    impl.registerPostPassesFn = &RegisterPostPassesInternal;
    impl.shutdownPostPassesFn = &ShutdownPostPassesInternal;
    if (impl.passesRegistered && !impl.postPassesRegistered) {
        (void)RegisterPostPassesInternal(impl);
    }
}

[[nodiscard]] R2D_NOINLINE Result<rhi::BindGroupHandle> ResolveOffscreenBindGroupInternal(
    Renderer2DImpl& impl, rhi::IDevice& device, bool isMesh, rhi::BindGroupLayoutHandle layout,
    const rhi::TextureViewHandle (&views)[4], rhi::SamplerHandle sampler) noexcept {
    const uint64_t seq = ++impl.offscreenSeq;
    uint32_t freeIdx = kOffscreenBindGroupCacheLimit;
    uint32_t lruIdx = kOffscreenBindGroupCacheLimit;
    uint64_t lruSeq = UINT64_MAX;
    for (uint32_t i = 0u; i < kOffscreenBindGroupCacheLimit; ++i) {
        Renderer2DImpl::OffscreenBindGroupEntry& e = impl.offscreenBgCache[i];
        if (!e.occupied) {
            if (freeIdx == kOffscreenBindGroupCacheLimit) {
                freeIdx = i;
            }
            continue;
        }
        if (e.retiring) continue;
        const bool viewsMatch = isMesh
                                    ? (e.views[0] == views[0])
                                    : (e.views[0] == views[0] && e.views[1] == views[1] && e.views[2] == views[2] &&
                                       e.views[3] == views[3]);
        if (e.isMesh == isMesh && e.sampler == sampler && viewsMatch && e.group.IsValid()) {
            e.lastUsedSeq = seq;
            return Result<rhi::BindGroupHandle>::Success(e.group);
        }
        if (e.lastUsedSeq < impl.pinnedFromSeq && e.lastUsedSeq < lruSeq) {
            lruSeq = e.lastUsedSeq;
            lruIdx = i;
        }
    }
    const uint32_t slotIdx = (freeIdx < kOffscreenBindGroupCacheLimit) ? freeIdx : lruIdx;
    if (slotIdx == kOffscreenBindGroupCacheLimit) {
        return MakeRendererError(ErrorCode::OutOfCapacity, "offscreen bindings pinned by pending frame", 86u);
    }
    Renderer2DImpl::OffscreenBindGroupEntry& dst = impl.offscreenBgCache[slotIdx];
    if (dst.occupied && dst.group.IsValid()) {
        const auto removed = device.DestroyBindGroup(dst.group);
        if (removed.IsErr()) return removed.GetError();
        dst.group = {};
    }
    rhi::BindGroupHandle created{};
    Result<void> step = Result<void>::Success();
    if (isMesh) {
        const rhi::BindGroupEntry entries[2] = {
            {0u, rhi::BindGroupResource::FromTextureView(views[0])},
            {1u, rhi::BindGroupResource::FromSampler(sampler)},
        };
        step = TakeHandle(
            device.CreateBindGroup(
                {R2D_LABEL("Runtime2D.OffscreenMeshBG"), layout, Span<const rhi::BindGroupEntry>(entries, 2u)}),
            created);
    } else {
        const rhi::BindGroupEntry entries[8] = {
            {0u, rhi::BindGroupResource::FromTextureView(views[0])},
            {1u, rhi::BindGroupResource::FromTextureView(views[1])},
            {2u, rhi::BindGroupResource::FromTextureView(views[2])},
            {3u, rhi::BindGroupResource::FromTextureView(views[3])},
            {4u, rhi::BindGroupResource::FromSampler(sampler)},
            {5u, rhi::BindGroupResource::FromSampler(sampler)},
            {6u, rhi::BindGroupResource::FromSampler(sampler)},
            {7u, rhi::BindGroupResource::FromSampler(sampler)},
        };
        step = TakeHandle(
            device.CreateBindGroup(
                {R2D_LABEL("Runtime2D.OffscreenQuadBG"), layout, Span<const rhi::BindGroupEntry>(entries, 8u)}),
            created);
    }
    if (step.IsErr()) {
        dst = Renderer2DImpl::OffscreenBindGroupEntry{};
        return step.GetError();
    }
    dst.occupied = true;
    dst.isMesh = isMesh;
    for (uint32_t k = 0u; k < 4u; ++k) {
        dst.views[k] = views[k];
    }
    dst.sampler = sampler;
    dst.group = created;
    dst.lastUsedSeq = seq;
    return Result<rhi::BindGroupHandle>::Success(created);
}

[[nodiscard]] R2D_NOINLINE Result<void> CreateSampledTextureInternal(rhi::IDevice& device, const char* label,
                                                                     uint32_t w, uint32_t h,
                                                                     rhi::TextureHandle& outTex,
                                                                     rhi::TextureViewHandle& outView) noexcept {
    rhi::TextureDesc td{};
    td.label = label != nullptr ? StringView(label) : StringView{};
    td.dimension = rhi::TextureDimension::Dim2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = rhi::Extent3D{w, h, 1u};
    td.mipLevels = 1u;
    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    Result<void> s = TakeHandle(device.CreateTexture(td), outTex);
    if (s.IsOk()) {
        rhi::TextureViewDesc tvd{};
        tvd.label = label != nullptr ? StringView(label) : StringView{};
        s = TakeHandle(device.CreateTextureView(outTex, tvd), outView);
    }
    return s;
}

void InvalidateOffscreenGroups(Renderer2DImpl& impl, rhi::IDevice& device, rhi::TextureViewHandle view) noexcept {
    if (!impl.destroyOffscreenGpuResourcesFn) return;
    for (uint32_t j = 0u; j < kOffscreenBindGroupCacheLimit; ++j) {
        auto& entry = impl.offscreenBgCache[j];
        if (!entry.occupied || entry.retiring) continue;
        for (uint32_t v = 0u; v < (entry.isMesh ? 1u : 4u); ++v) {
            if (entry.views[v] != view) continue;
            RetireOffscreenGroup(impl, device, entry);
            break;
        }
    }
}

R2D_NOINLINE bool RetireExternalViewEntryInternal(Renderer2DImpl& impl, rhi::IDevice* device, bool live,
                                                  uint32_t curEpoch,
                                                  const Renderer2DImpl::ExternalViewEntry& e) noexcept {
    if (e.texture.IsValid()) {
        (void)impl.renderPipeline.StateTracker().UnregisterTexture(e.texture.value);
    }
    if (e.view.IsValid()) {
        (void)impl.batchFrames.InvalidateView(e.view);
        ++impl.externalViewStats.invalidations;
        if (live && device != nullptr) {
            const bool inFlight =
                e.lastUsedToken.IsValid() && e.lastUsedToken.epoch == curEpoch && !device->IsComplete(e.lastUsedToken);
            // DestroyTextureView immediately unblocks DestroyTexture(tex) while RHI's
            // fence-gated deferred deletion retires the backend view in FIFO order.
            InvalidateOffscreenGroups(impl, *device, e.view);
            if (e.view.DeviceEpoch() == curEpoch && !device->DestroyTextureView(e.view)) {
                // Preserve ownership while a cached group or a full queue blocks release.
                return impl.retiredExternalViews.TryPushBack({e.view, e.lastUsedToken, curEpoch});
            }
            if (inFlight) {
                Renderer2DImpl::RetiredExternalViewEntry re{};
                re.view = rhi::TextureViewHandle{};
                re.retireToken = e.lastUsedToken;
                re.deviceEpoch = curEpoch;
                if (!impl.retiredExternalViews.TryPushBack(re)) {
                    ++impl.externalViewStats.reclaims;
                }
            } else {
                ++impl.externalViewStats.reclaims;
            }
        }
    }
    return true;
}

R2D_NOINLINE void SweepStaleExternalViewsInternal(Renderer2DImpl& impl, rhi::IDevice* device,
                                                  uint32_t deviceGeneration) noexcept {
    if (impl.externalViewCount == 0u || device == nullptr) {
        return;
    }
    const uint32_t curEpochSweep = device->GetEpoch();
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < impl.externalViewCount; ++i) {
        const Renderer2DImpl::ExternalViewEntry& e = impl.externalViews[i];
        if ((e.deviceGeneration == deviceGeneration && device->GetTextureDesc(e.texture).IsOk()) ||
            !RetireExternalViewEntryInternal(impl, device, true, curEpochSweep, e)) {
            if (kept != i) {
                impl.externalViews[kept] = e;
            }
            ++kept;
        }
    }
    for (uint32_t i = kept; i < impl.externalViewCount; ++i) {
        impl.externalViews[i] = Renderer2DImpl::ExternalViewEntry{};
    }
    impl.externalViewCount = kept;
    impl.externalViewStats.activeCount = kept;
    impl.externalViewStats.retiredPendingCount = static_cast<uint32_t>(impl.retiredExternalViews.Size());
}

[[nodiscard]] R2D_NOINLINE Result<void> RejectBusyFrameSlotInternal(Renderer2DImpl& impl, bool localSlotExhausted,
                                                                    uint32_t waitIdleCalls, uint32_t readbackCount,
                                                                    RenderFrameStats* outStats,
                                                                    Error error) noexcept {
    if (localSlotExhausted) {
        ++impl.localBusyFrameRejections;
    }
    const render::BatchFrameStats2D bfs = impl.batchFrames.Stats();
    RenderGraphTelemetry& tel = impl.lastTelemetry;
    tel.busyFrameRejections = bfs.busyFrames + impl.localBusyFrameRejections;
    tel.lastTotalSegments = 0u;
    tel.lastSucceededSegments = 0u;
    tel.lastFailedSegmentIndex = UINT32_MAX;
    tel.lastAllSegmentsSucceeded = false;
    tel.lastPresented = false;
    tel.lastPartialExecutionSuspected = false;
    tel.lastValidPrefixToken = {};
    tel.lastFailureCode = static_cast<uint32_t>(error.code);
    tel.lastFailedPassOrdinal = 0u;
    tel.renderGraphCompileNs = 0u;
    tel.encodeDurationNs = 0u;
    tel.presentDurationNs = 0u;
    if (outStats != nullptr) {
        *outStats = RenderFrameStats{};
        outStats->waitIdleCalls = waitIdleCalls;
        outStats->readbackCount = readbackCount;
    }
    if (error.code == ErrorCode::OutOfCapacity) {
        error.sourceTag = StringView(detail::kFrameSlotBackpressureSource);
    }
    return error;
}

[[nodiscard]] R2D_NOINLINE Result<void> RegisterFrameViewsInternal(Renderer2DImpl& impl,
                                                                   const rhi::TextureHandle (&coreTex)[4],
                                                                   const rhi::TextureViewHandle (&coreView)[4],
                                                                   const uint64_t (&coreGen)[4]) noexcept {
    Result<void> r = Result<void>::Success();
    for (uint32_t i = 0u; i < 4u && r.IsOk(); ++i) {
        r = impl.batchFrames.RegisterView(coreTex[i], coreView[i], coreGen[i]);
    }
    if (r.IsOk() && impl.registerProjectTextureViewsFn != nullptr) {
        r = impl.registerProjectTextureViewsFn(impl);
    }
    for (uint32_t i = 0u; i < impl.externalViewCount && r.IsOk(); ++i) {
        r = impl.batchFrames.RegisterView(impl.externalViews[i].texture, impl.externalViews[i].view,
                                          impl.externalViews[i].generation);
    }
    return r;
}

[[nodiscard]] R2D_NOINLINE Result<void> ResolveAndAddBatchBindGroupInternal(
    Renderer2DImpl& impl, StringView label, rhi::BindGroupLayoutHandle layout,
    Span<const rhi::BindGroupEntry> entries, rhi::BindGroupHandle viewportBg) noexcept {
    rhi::BindGroupHandle texBg{};
    Result<void> step = TakeHandle(impl.batchFrames.ResolveGroup({label, layout, entries}), texBg);
    if (step.IsOk()) {
        const rhi::BindGroupHandle pair[2] = {texBg, viewportBg};
        step = impl.batchFrames.AddBatch(Span<const rhi::BindGroupHandle>(pair, 2u), 0u);
    }
    return step;
}

R2D_NOINLINE void RecordFrameTelemetryInternal(Renderer2DImpl& impl, const render::SegmentedSubmitResult& segResult,
                                               Result<void> step, rhi::SubmissionToken retireToken, uint32_t slotIdx,
                                               uint32_t deviceGeneration, uint64_t encodeStartNs,
                                               uint64_t presentStartNs, uint64_t presentEndNs) noexcept {
    const render::FramePlanStats& ps = impl.renderPipeline.LastPlanStats();
    const render::BatchFrameStats2D bfs = impl.batchFrames.Stats();
    RenderGraphTelemetry& tel = impl.lastTelemetry;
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
    tel.lastFailedPassOrdinal = impl.renderPipeline.LastFailure().passOrdinal;
    tel.bindGroupCacheLimit = static_cast<uint32_t>(bfs.cacheLimit);
    tel.bindGroupCacheLive = static_cast<uint32_t>(bfs.cachedGroups);
    tel.bindGroupCacheHits = bfs.hits;
    tel.bindGroupCacheCreates = bfs.creates;
    tel.bindGroupCacheEvictions = bfs.evictions;
    tel.busyFrameRejections = bfs.busyFrames + impl.localBusyFrameRejections;
    tel.activeFrameSlot = slotIdx;
    tel.deviceGeneration = deviceGeneration;
    tel.renderGraphCompileNs = ps.compileDurationAvailable ? ps.compileDurationNs : 0u;
    tel.encodeDurationNs = presentStartNs >= encodeStartNs ? (presentStartNs - encodeStartNs) : 0u;
    tel.presentDurationNs = presentEndNs >= presentStartNs ? (presentEndNs - presentStartNs) : 0u;
}

R2D_NOINLINE void SeedTextureInTracker(Renderer2DImpl& impl, rhi::IDevice& device, rhi::TextureHandle tex,
                                       rhi::ResourceLayout layout = rhi::ResourceLayout::CopyDst,
                                       bool forceLayoutSync = false) noexcept {
    if (!tex.IsValid()) {
        return;
    }
    rhi::ResourceStateTracker& tracker = impl.renderPipeline.StateTracker();
    const Result<rhi::NormalizedTextureDesc> td = device.GetTextureDesc(tex);
    if (td.IsErr()) {
        return;
    }
    if (!tracker.HasResource(rhi::ResourceKind::Texture, tex.value)) {
        (void)tracker.RegisterTexture(tex.value, td.Value());
    }
    if (!forceLayoutSync) {
        const Result<bool> alreadyValid =
            tracker.IsTextureSubresourceValid(tex, 0u, 0u, rhi::TextureAspect::Color, false);
        if (alreadyValid.IsOk() && alreadyValid.Value()) {
            return;
        }
    }
    // TD-015: Never forge fullCoverage=true for uninitialized or partially written textures.
    // Sync committed validity strictly from RHI device ground truth.
    if (device.IsTextureSubresourceWritten(tex, 0u, 0u, rhi::TextureAspect::Color)) {
        const rhi::Extent3D ext{td.Value().extent.width, td.Value().extent.height, 1u};
        (void)tracker.MarkExternalTextureRegionWritten(tex, 0u, 0u, rhi::TextureAspect::Color,
                                                       rhi::Origin3D{0u, 0u, 0u}, ext, layout, true);
    }
}

R2D_NOINLINE void SeedBufferInTracker(Renderer2DImpl& impl, rhi::IDevice& device, rhi::BufferHandle buf) noexcept {
    if (!buf.IsValid()) {
        return;
    }
    rhi::ResourceStateTracker& tracker = impl.renderPipeline.StateTracker();
    const Result<rhi::NormalizedBufferDesc> bd = device.GetBufferDesc(buf);
    if (bd.IsErr()) {
        return;
    }
    const uint64_t bufSize = bd.Value().size;
    if (!tracker.HasResource(rhi::ResourceKind::Buffer, buf.value)) {
        (void)tracker.RegisterBuffer(buf.value, bufSize);
    }
    // TD-015: Mirror ONLY true committed written byte intervals from the device (never forge fullCoverage).
    impl.bufferRangesScratch.Clear();
    if (device.GetBufferWrittenRanges(buf, impl.bufferRangesScratch).IsErr()) {
        return;
    }
    for (size_t i = 0u; i < impl.bufferRangesScratch.Size(); ++i) {
        const rhi::BufferValidRange& r = impl.bufferRangesScratch.Data()[i];
        if (r.size > 0u) {
            (void)tracker.MarkExternalBufferWritten(buf, r.offset, r.size, true);
        }
    }
}

void ShutdownShaderLibraryOnly(Renderer2DImpl& impl) noexcept {
    if (impl.projectWarmup != nullptr && impl.projectWarmup->shaderLibrary != nullptr) {
        if (impl.projectWarmup->lease.IsValid()) {
            (void)impl.projectWarmup->shaderLibrary->ReleasePackageLease(impl.projectWarmup->lease);
            impl.projectWarmup->lease = {};
        }
        impl.projectWarmup->shaderLibrary->Shutdown();
        impl.projectWarmup->shaderLibrary->~ShaderLibrary();
        if (impl.allocator.IsValid()) {
            impl.allocator.deallocate(impl.allocator.state, impl.projectWarmup->shaderLibrary,
                                      sizeof(shader::ShaderLibrary), alignof(shader::ShaderLibrary));
        }
        impl.projectWarmup->shaderLibrary = nullptr;
    }
}

R2D_NOINLINE void ShutdownProjectWarmupInternal(Renderer2DImpl& impl, bool freeState) noexcept {
    if (impl.projectWarmup == nullptr) {
        return;
    }
    impl.projectWarmup->pipelineIndex.Reset();
    ShutdownShaderLibraryOnly(impl);
    if (freeState) {
        impl.projectWarmup->activeWarmupManifest.Reset();
        impl.projectWarmup->pipelineKeyStrings.Reset();
        impl.projectWarmup->pipelineLookups.Reset();
        impl.projectWarmup->cachedWarmupManifestJson.Release();
        impl.projectWarmup->cachedWarmupBundleBytes.Reset();
        impl.projectWarmup->~ProjectWarmupState();
        if (impl.allocator.IsValid()) {
            impl.allocator.deallocate(impl.allocator.state, impl.projectWarmup,
                                      sizeof(Renderer2DImpl::ProjectWarmupState),
                                      alignof(Renderer2DImpl::ProjectWarmupState));
        }
        impl.projectWarmup = nullptr;
        impl.warmupBuiltins = nullptr;
        impl.rebindProjectWarmup = nullptr;
        impl.shutdownProjectWarmup = nullptr;
        impl.recordPipelineHit = nullptr;
    }
}

struct BlendSpec {
    bool enabled;
    rhi::BlendFactor srcColor;
    rhi::BlendFactor dstColor;
    rhi::BlendFactor srcAlpha;
    rhi::BlendFactor dstAlpha;
};
static constexpr BlendSpec kBlends[5] = {
    {true, rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One,
     rhi::BlendFactor::OneMinusSrcAlpha},
    {true, rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One,
     rhi::BlendFactor::OneMinusSrcAlpha},
    {false, rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendFactor::One, rhi::BlendFactor::Zero},
    {true, rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendFactor::One},
    {true, rhi::BlendFactor::DstColor, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendFactor::One,
     rhi::BlendFactor::OneMinusSrcAlpha},
};

constexpr uint32_t kBuiltinCount = 10u;

// Names are part of package identity and diagnostics, not the device's blend state.
// Keep the first four counters in their historical order.
[[nodiscard]] constexpr const char* BuiltinName(uint32_t index) noexcept {
    constexpr const char* names[kBuiltinCount] = {
        shader::kRuntime2DBuiltins[0].name, shader::kRuntime2DBuiltins[1].name,
        shader::kRuntime2DBuiltins[2].name, shader::kRuntime2DBuiltins[3].name,
        "Runtime2D.QuadOpaque", "Runtime2D.QuadAdditive", "Runtime2D.QuadMultiply",
        "Runtime2D.MeshOpaque", "Runtime2D.MeshAdditive", "Runtime2D.MeshMultiply",
    };
    return names[index];
}

R2D_NOINLINE void RecordBuiltinPipelineHitInternal(Renderer2DImpl& impl, const Renderer2D& renderer,
                                                   rhi::RenderPipelineHandle pipeline, uint32_t curEpoch) noexcept {
    uint32_t builtinIdx = kBuiltinCount;
    if (pipeline == renderer.QuadAlphaPipeline()) {
        builtinIdx = 0u;
    } else if (pipeline == renderer.QuadPremulPipeline()) {
        builtinIdx = 1u;
    } else if (pipeline == renderer.MeshAlphaPipeline()) {
        builtinIdx = 2u;
    } else if (pipeline == renderer.MeshPremulPipeline()) {
        builtinIdx = 3u;
    } else if (pipeline == renderer.QuadOpaquePipeline()) {
        builtinIdx = 4u;
    } else if (pipeline == renderer.QuadAdditivePipeline()) {
        builtinIdx = 5u;
    } else if (pipeline == renderer.QuadMultiplyPipeline()) {
        builtinIdx = 6u;
    } else if (pipeline == renderer.MeshOpaquePipeline()) {
        builtinIdx = 7u;
    } else if (pipeline == renderer.MeshAdditivePipeline()) {
        builtinIdx = 8u;
    } else if (pipeline == renderer.MeshMultiplyPipeline()) {
        builtinIdx = 9u;
    }
    if (impl.warmupStats.builtinPipelinesRequired == 4u && builtinIdx >= 4u && builtinIdx < kBuiltinCount) {
        builtinIdx = builtinIdx < 7u ? 0u : 2u;
    }
    if (impl.projectWarmup == nullptr || builtinIdx >= kBuiltinCount) {
        ++impl.warmupStats.pipelineIndexMisses;
        return;
    }
    const char* builtinName = BuiltinName(builtinIdx);
    const Result<uint32_t> hit =
        impl.projectWarmup->pipelineIndex.Find(MakePipelineLookup(StringView(builtinName)), curEpoch);
    if (hit.IsOk() && hit.Value() == builtinIdx) {
        ++impl.warmupStats.pipelineIndexHits;
        if (builtinIdx < 4u) {
            ++impl.warmupStats.builtinFrameHits[builtinIdx];
        }
    } else {
        ++impl.warmupStats.pipelineIndexMisses;
    }
}

[[nodiscard]] R2D_NOINLINE Result<void> EnsureProjectWarmupStateInternal(Renderer2DImpl& impl) noexcept {
    if (impl.projectWarmup != nullptr) {
        return Result<void>::Success();
    }
    if (!impl.allocator.IsValid()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "warmup allocator invalid", 40u));
    }
    void* mem = impl.allocator.allocate(impl.allocator.state, sizeof(Renderer2DImpl::ProjectWarmupState),
                                        alignof(Renderer2DImpl::ProjectWarmupState));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "warmup state alloc failed", 40u));
    }
    impl.projectWarmup = new (mem) Renderer2DImpl::ProjectWarmupState(impl.allocator);
    impl.shutdownProjectWarmup = &ShutdownProjectWarmupInternal;
    impl.recordPipelineHit = &RecordBuiltinPipelineHitInternal;
    return Result<void>::Success();
}

[[nodiscard]] R2D_NOINLINE Result<void> BuildWarmupIndex(AllocatorContext allocator,
                                                         Renderer2DImpl::ProjectWarmupState& pw,
                                                         ShaderWarmupStats& stats, uint32_t deviceEpoch) noexcept {
    // The index borrows both arrays. Never invalidate the previous spans until
    // Build has verified uniqueness and allocated its complete sorted order.
    Array<String> keys(allocator);
    Array<shader::PipelineLookup> lookups(allocator);
    const uint32_t builtinCount = pw.package.IsLoaded() ? kBuiltinCount : 4u;
    const size_t projCount = pw.activeWarmupManifest.IsLoaded() ? pw.activeWarmupManifest.EntryCount() : 0u;
    if (projCount > UINT32_MAX - builtinCount) {
        return MakeRendererError(ErrorCode::OutOfCapacity, "pipeline index too large", 40u);
    }
    const size_t total = builtinCount + projCount;

    if (!keys.Reserve(total) || !lookups.Reserve(total)) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "pipeline index reserve failed", 40u));
    }

    for (uint32_t i = 0u; i < builtinCount; ++i) {
        String s(allocator);
        if (!s.TryAssign(StringView(BuiltinName(i))) ||
            !keys.TryPushBack(std::move(s))) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfMemory, "builtin pipeline key alloc failed", 41u));
        }
    }
    for (size_t i = 0u; i < projCount; ++i) {
        const shader::WarmupEntry* entry = pw.activeWarmupManifest.Entry(i);
        if (entry == nullptr) {
            return MakeRendererError(ErrorCode::InvalidState, "missing manifest entry", 42u);
        }
        String s(allocator);
        if (!s.TryAssign(entry->variantKey.View()) || !keys.TryPushBack(std::move(s))) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfMemory, "project pipeline key alloc failed", 42u));
        }
    }
    for (size_t i = 0u; i < keys.Size(); ++i) {
        const StringView sv = keys.Data()[i].View();
        (void)lookups.TryPushBack(MakePipelineLookup(sv));
    }

    Result<void> built = pw.pipelineIndex.Build(allocator, lookups.AsSpan(), deviceEpoch);
    if (built.IsErr()) {
        return built;
    }
    pw.pipelineKeyStrings = std::move(keys);
    pw.pipelineLookups = std::move(lookups);
    stats.builtinPipelinesRequired = static_cast<uint32_t>(builtinCount);
    stats.builtinPipelinesCreated = static_cast<uint32_t>(builtinCount);
    stats.pipelineIndexEntries = static_cast<uint32_t>(pw.pipelineLookups.Size());
    stats.deviceEpoch = deviceEpoch;
    return Result<void>::Success();
}

[[nodiscard]] R2D_NOINLINE Result<void> RebuildPipelineIndexInternal(Renderer2DImpl& impl,
                                                                     uint32_t deviceEpoch) noexcept {
    const auto ensured = EnsureProjectWarmupStateInternal(impl);
    if (ensured.IsErr()) {
        return ensured;
    }
    return BuildWarmupIndex(impl.allocator, *impl.projectWarmup, impl.warmupStats, deviceEpoch);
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
    return shader::DeviceDiskCacheIdentity(device, EffectiveShaderTargetBackend(device.GetBackendType()),
                                           impl.buildId.View());
}

[[nodiscard]] R2D_NOINLINE Result<void> ConfigureWarmupLibrary(const Renderer2DImpl& impl, rhi::IDevice& device,
                                                               const shader::ShaderPackageManifest& package,
                                                               shader::ShaderLibrary& library) noexcept {
    const rhi::BackendType effectiveBackend = EffectiveShaderTargetBackend(device.GetBackendType());
    shader::ShaderLibraryConfig cfg{};
    cfg.targetBackend = effectiveBackend;
    if (package.IsLoaded()) {
        cfg.graphicsProfile = rhi::ResolveGraphicsProfile(package.Target(), package.BackendName());
#if defined(NOVA_BACKEND_METAL)
        cfg.metalMinIosVersion = NOVA_IOS_MIN_VERSION;
        cfg.metalMslVersion = NOVA_MSL_VERSION;
#endif
    }
    cfg.missingPolicy = shader::MissingVariantPolicy::StrictFail;
    cfg.verifyPayloadDigestOnLoad = true;
    cfg.diskCacheIdentity = MakeRuntimeDiskCacheIdentity(impl, device);
    return library.Initialize(impl.allocator, device, cfg);
}

[[nodiscard]] R2D_NOINLINE Result<void> InitializeShaderLibraryInternal(Renderer2DImpl& impl,
                                                                        rhi::IDevice& device) noexcept {
    const auto ensured = EnsureProjectWarmupStateInternal(impl);
    if (ensured.IsErr()) {
        return ensured;
    }
    auto library = MakeUnique<shader::ShaderLibrary>(impl.allocator);
    if (!library) {
        return MakeRendererError(ErrorCode::OutOfMemory, "ShaderLibrary alloc failed", 43u);
    }
    const auto init = ConfigureWarmupLibrary(impl, device, impl.projectWarmup->package, *library);
    if (init.IsErr()) {
        return init;
    }
    ShutdownShaderLibraryOnly(impl);
    impl.projectWarmup->shaderLibrary = library.Release();
    return Result<void>::Success();
}

[[nodiscard]] R2D_NOINLINE Result<void> RebindProjectWarmupInternal(Renderer2DImpl& impl,
                                                                    rhi::IDevice& device) noexcept {
    Result<void> step = RebuildPipelineIndexInternal(impl, device.GetEpoch());
    if (step.IsOk()) {
        step = InitializeShaderLibraryInternal(impl, device);
    }
    if (step.IsOk() && impl.projectWarmup != nullptr && impl.projectWarmup->activeWarmupManifest.IsLoaded()) {
        impl.warmupStats.diskCacheCompatible = impl.projectWarmup->activeWarmupManifest.Header().MatchesRuntime(
            MakeRuntimeDiskCacheIdentity(impl, device));
        impl.warmupStats.diskCacheResetRequired = !impl.warmupStats.diskCacheCompatible;
        // Rebind may not advertise warmed entries from the lost generation.
        impl.warmupStats.projectEntriesWarmed = 0u;
        if (impl.projectWarmup->cachedWarmupBundleBytes.IsEmpty()) {
            return step;
        }
        Result<shader::MountReport> mr = impl.projectWarmup->shaderLibrary->MountProjectBundle(
            impl.projectWarmup->cachedWarmupBundleBytes.AsSpan(), impl.projectWarmup->activeWarmupManifest);
        if (mr.IsErr()) {
            return mr.GetError();
        }
        shader::WarmupReport wr{};
        const auto warmed = impl.projectWarmup->shaderLibrary->WarmupFromManifest(
            impl.projectWarmup->activeWarmupManifest, shader::WarmupTier::Optional, &wr);
        if (warmed.IsErr()) {
            return warmed.GetError();
        }
        impl.warmupStats.projectEntriesTotal = wr.totalEntries;
        impl.warmupStats.projectEntriesWarmed = wr.succeeded;
        impl.warmupStats.diskCacheCompatible = wr.diskCacheCompatible;
        impl.warmupStats.diskCacheResetRequired = wr.diskCacheResetRequired;
    }
    return step;
}

[[nodiscard]] R2D_NOINLINE Result<asset::UploadTicket> BeginSpriteUpload(Renderer2DImpl& impl,
                                                                         Span<const uint8_t> nrg1Bytes) noexcept {
    const uint64_t digest = Fnv1a64(nrg1Bytes.Data(), nrg1Bytes.Size());
    // DEF-35-01: Retrying the exact same sprite payload after a GPU submit / ring failure
    // reuses the already-published CPU version instead of double-bumping publishedVersion.
    if (impl.failedUploadVersion != 0u && impl.failedUploadVersion == impl.lastCpuAssetVersion &&
        impl.failedUploadSize == static_cast<uint32_t>(nrg1Bytes.Size()) && impl.failedUploadDigest == digest &&
        impl.failedUploadHandle.IsValid() && impl.spriteHydration->NeedsUpload()) {
        bool exactRetryMatch = false;
        {
            Result<asset::ReadLease> existingLease = impl.assetManager->Acquire(impl.failedUploadHandle);
            if (existingLease.IsOk()) {
                const Span<const uint8_t> existingBytes = existingLease.Value().Bytes();
                exactRetryMatch = existingLease.Value().Ticket().version == impl.failedUploadVersion &&
                                  existingBytes.Size() == nrg1Bytes.Size() &&
                                  (existingBytes.IsEmpty() ||
                                   memcmp(existingBytes.Data(), nrg1Bytes.Data(), nrg1Bytes.Size()) == 0);
            }
        }
        if (exactRetryMatch) {
            impl.stagedSprite.active = false;
            Result<asset::UploadTicket> retryUp = impl.spriteHydration->Upload();
            if (retryUp.IsOk()) {
                impl.failedUploadVersion = 0u;
                impl.failedUploadSize = 0u;
                impl.failedUploadDigest = 0u;
                impl.failedUploadHandle = {};
            }
            return retryUp;
        }
    }

    if (impl.lastCpuAssetVersion == UINT64_MAX) {
        return MakeRendererError(ErrorCode::OutOfCapacity, "sprite asset version exhausted", 44u);
    }
    const asset::AssetKey key{kSpriteAtlasAssetGuid, asset::AssetType::Texture, 0u};
    const uint64_t nextVersion = impl.lastCpuAssetVersion + 1u;
    const asset::Content content{nextVersion, static_cast<uint32_t>(nrg1Bytes.Size()), digest};

    Result<asset::VisualRequest> req = impl.spriteHydration->RequestTexture(key, content);
    if (req.IsErr()) {
        return req.GetError();
    }
    impl.lastCpuAssetVersion = nextVersion;
    impl.failedUploadVersion = 0u;
    impl.failedUploadSize = 0u;
    impl.failedUploadDigest = 0u;
    impl.failedUploadHandle = {};
    // RequestTexture has superseded any pending transfer, even if Publish or Upload fails below.
    impl.stagedSprite.active = false;
    const asset::LoadTicket ticket = req.Value().request.subscription.ticket;
    if (req.Value().request.started) {
        Result<void> comp = impl.assetManager->Complete(ticket, nrg1Bytes);
        if (comp.IsErr()) {
            (void)impl.assetManager->Fail(ticket, comp.Code());
            return comp.GetError();
        }
        Result<void> pub = impl.assetManager->Publish(ticket);
        if (pub.IsErr()) {
            return pub.GetError();
        }
    }
    Result<asset::UploadTicket> up = impl.spriteHydration->Upload();
    if (up.IsErr()) {
        impl.failedUploadVersion = nextVersion;
        impl.failedUploadSize = static_cast<uint32_t>(nrg1Bytes.Size());
        impl.failedUploadDigest = digest;
        impl.failedUploadHandle = req.Value().request.handle;
    }
    return up;
}

[[nodiscard]] R2D_NOINLINE Result<void> WaitForSpriteUpload(rhi::IDevice& device,
                                                            rhi::SubmissionToken token) noexcept {
    device.Poll();
    return device.IsComplete(token) ? Result<void>::Success() : device.WaitIdle();
}

[[nodiscard]] R2D_NOINLINE Result<void> FinishSpriteUpload(Renderer2DImpl& impl, asset::UploadTicket ticket,
                                                           rhi::SubmissionToken retireAfterFence,
                                                           rhi::TextureHandle& outTex, rhi::TextureViewHandle& outView,
                                                           asset::ReadLease& outLease) noexcept {
    const asset::AssetHandle<asset::Texture> handle{ticket.cpu.index, ticket.cpu.generation};
    Result<asset::ReadLease> lease = impl.assetManager->Acquire(handle);
    if (lease.IsErr()) {
        return lease.GetError();
    }
    Result<void> fin = impl.spriteHydration->Finish(ticket, retireAfterFence);
    if (fin.IsErr()) {
        return fin;
    }
    const rhi::TextureHandle newTex = impl.spriteHydration->Visual();
    // The hydrator publishes and owns the texture and view as a pair.
    const rhi::TextureViewHandle newView = impl.spriteHydration->VisualView();
    if (!newTex.IsValid() || !newView.IsValid()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidHandle, "hydrated visual pair invalid", 45u));
    }
    outTex = newTex;
    outView = newView;
    outLease = std::move(lease.Value());
    return Result<void>::Success();
}

[[nodiscard]] R2D_NOINLINE Result<void> PublishSpriteThroughAssetManagerSync(
    Renderer2DImpl& impl, rhi::IDevice& device, Span<const uint8_t> nrg1Bytes, SpriteAssetSourceKind sourceKind,
    rhi::TextureHandle& outTex, rhi::TextureViewHandle& outView, asset::ReadLease& outLease) noexcept {
    Result<asset::UploadTicket> up = BeginSpriteUpload(impl, nrg1Bytes);
    if (up.IsErr()) {
        return up.GetError();
    }
    Result<void> wait = WaitForSpriteUpload(device, up.Value().gpu);
    if (wait.IsErr()) {
        return wait;
    }
    Result<void> fin =
        FinishSpriteUpload(impl, up.Value(), impl.lastSubmittedFrameToken, outTex, outView, outLease);
    if (fin.IsOk()) {
        impl.spriteSourceKind = sourceKind;
    }
    return fin;
}

#include "renderer_shader_v2.inc"

} // namespace

Result<void> Renderer2D::CreateDeviceResources() noexcept {
    if (m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2DImpl missing", 1u));
    }

    const uint64_t cachedSpriteBytes =
        static_cast<uint64_t>(m_spriteAtlasWidth) * static_cast<uint64_t>(m_spriteAtlasHeight) * 4u;
    // A rejected upload may have replaced the CPU slot. Only the lease associated
    // with the displayed texture is authoritative for recovery after a trim.
    const auto recovery = m_impl->activeSpriteLease.Bytes();
    const bool restoreExternalSprite = m_externalSpriteLoaded && m_spriteAtlasWidth > 0u && m_spriteAtlasHeight > 0u &&
                                       recovery.Size() == cachedSpriteBytes + 8u;
    if (m_externalSpriteLoaded && !restoreExternalSprite) {
        return MakeRendererError(ErrorCode::InvalidState, "missing published sprite recovery lease", 45u);
    }

    Result<void> step = CreateSampledTextureInternal(*m_device, R2D_CSTR("Runtime2D.WhiteTex"), 4u, 4u, m_whiteTex,
                                                     m_whiteView);
    if (step.IsOk()) {
        step = CreateSampledTextureInternal(*m_device, R2D_CSTR("Runtime2D.ParticleAtlas"), 32u, 32u, m_particleTex,
                                            m_particleView);
    }
    if (step.IsOk()) {
        step = CreateSampledTextureInternal(*m_device, R2D_CSTR("Runtime2D.TrailTex"), 16u, 16u, m_trailTex,
                                            m_trailView);
    }

    if (step.IsOk()) {
        uint8_t whitePx[4u * 4u * 4u]{};
        BuildWhitePixels(whitePx, 4u, 4u);
        step = UploadTextureRGBA8(m_whiteTex, 4u, 4u, Span<const uint8_t>(whitePx, sizeof(whitePx)));
    }
    if (step.IsOk()) {
        Array<uint8_t> partPx(m_allocator);
        if (!partPx.Reserve(32u * 32u * 4u)) {
            step = Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "particle atlas OOM", 45u));
        } else {
            for (size_t i = 0u; i < 32u * 32u * 4u; ++i) {
                (void)partPx.TryPushBack(0u);
            }
            BuildParticleAtlasPixels(partPx.Data(), 32u, 32u);
            step = UploadTextureRGBA8(m_particleTex, 32u, 32u, partPx.AsSpan());
        }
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
            // Single source of truth: matches asset::kDefaultMaxAssetBytes (2048^2 RGBA8 + 8 B NRG1).
            asset::Limits limits{};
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
            for (uint32_t r = 0u; r < m_impl->spriteActiveReaders; ++r) {
                m_impl->spriteHydration->AcquireReaderLease();
            }
        }
        if (step.IsOk()) {
            if (restoreExternalSprite) {
                asset::ReadLease nextLease{};
                step = PublishSpriteThroughAssetManagerSync(*m_impl, *m_device, recovery, m_impl->spriteSourceKind,
                                                            m_spriteAtlasTex, m_spriteAtlasView, nextLease);
                if (step.IsOk()) {
                    m_impl->activeSpriteLease = std::move(nextLease);
                    ++m_impl->spriteViewGen;
                }
            } else {
                Array<uint8_t> atlasPx(m_allocator);
                if (!atlasPx.Reserve(96u * 96u * 4u)) {
                    step = Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "sprite atlas OOM", 48u));
                } else {
                    for (size_t i = 0u; i < 96u * 96u * 4u; ++i) {
                        (void)atlasPx.TryPushBack(0u);
                    }
                    BuildSpriteAtlasPixels(atlasPx.Data(), 96u, 96u);
                    Result<Array<uint8_t>> packed = PackNrg1Texture(m_allocator, 96u, 96u, atlasPx.AsSpan());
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
    }

    if (step.IsOk() && m_createOffscreenTarget) {
        step = CreateOffscreenTarget(m_width, m_height);
    }

    if (step.IsOk()) {
        rhi::SamplerDesc sd{};
        sd.label = R2D_LABEL("Runtime2D.NearestSampler");
        sd.minFilter = rhi::FilterMode::Nearest;
        sd.magFilter = rhi::FilterMode::Nearest;
        sd.addressU = rhi::AddressMode::ClampToEdge;
        sd.addressV = rhi::AddressMode::ClampToEdge;
        step = TakeHandle(m_device->CreateSampler(sd), m_nearestSampler);
    }
    if (step.IsOk()) {
        rhi::SamplerDesc lsd{};
        lsd.label = R2D_LABEL("Runtime2D.LinearSampler");
        lsd.minFilter = rhi::FilterMode::Linear;
        lsd.magFilter = rhi::FilterMode::Linear;
        lsd.addressU = rhi::AddressMode::ClampToEdge;
        lsd.addressV = rhi::AddressMode::ClampToEdge;
        step = TakeHandle(m_device->CreateSampler(lsd), m_linearSampler);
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
                {R2D_LABEL("Runtime2D.QuadTexBGL"), 0u, Span<const rhi::BindingLayoutEntry>(quadEntries, 8u)}),
            m_quadTexBgl);
    }
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry meshEntries[2] = {
            {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
            {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
        };
        step = TakeHandle(
            m_device->CreateBindGroupLayout(
                {R2D_LABEL("Runtime2D.MeshTexBGL"), 0u, Span<const rhi::BindingLayoutEntry>(meshEntries, 2u)}),
            m_meshTexBgl);
    }
    if (step.IsOk()) {
        const rhi::BindingLayoutEntry vpEntry{0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex, 1u};
        step = TakeHandle(
            m_device->CreateBindGroupLayout(
                {R2D_LABEL("Runtime2D.ViewportBGL"), 1u, Span<const rhi::BindingLayoutEntry>(&vpEntry, 1u)}),
            m_viewportBgl);
    }
    if (step.IsOk()) {
        const rhi::BindGroupLayoutHandle quadGroups[2] = {m_quadTexBgl, m_viewportBgl};
        step = TakeHandle(
            m_device->CreatePipelineLayout(
                {R2D_LABEL("Runtime2D.QuadPL"), Span<const rhi::BindGroupLayoutHandle>(quadGroups, 2u)}),
            m_quadPipeLayout);
    }
    if (step.IsOk()) {
        const rhi::BindGroupLayoutHandle meshGroups[2] = {m_meshTexBgl, m_viewportBgl};
        step = TakeHandle(
            m_device->CreatePipelineLayout(
                {R2D_LABEL("Runtime2D.MeshPL"), Span<const rhi::BindGroupLayoutHandle>(meshGroups, 2u)}),
            m_meshPipeLayout);
    }

    const bool packaged = m_impl->warmupBuiltins != nullptr;
    const Renderer2DImpl::BuiltinTargets targets{
        m_quadPipeLayout, m_meshPipeLayout, m_colorFormat,
        {&m_quadAlphaPipeline, &m_quadPremulPipeline, &m_meshAlphaPipeline, &m_meshPremulPipeline,
         &m_quadOpaquePipeline, &m_quadAdditivePipeline, &m_quadMultiplyPipeline,
         &m_meshOpaquePipeline, &m_meshAdditivePipeline, &m_meshMultiplyPipeline}};
    if (step.IsOk() && packaged) {
        step = m_impl->warmupBuiltins(*m_impl, *m_device, targets);
    }
    if (step.IsOk() && !packaged) {
        struct ShaderSpec {
            StringView label;
            rhi::ShaderStage stage;
            const char* entry;
            StringView code;
            rhi::ShaderModuleHandle* out;
        };
#if !NOVA_R2D_NATIVE_PACKAGE
        const bool isNull = (m_device->GetBackendType() == rhi::BackendType::Null);
#endif
        const ShaderSpec specs[4] = {
#if NOVA_R2D_NATIVE_PACKAGE
            // Only NullDevice fixtures may reach this branch in native builds.
            {R2D_LABEL("Runtime2D.QuadVS"), rhi::ShaderStage::Vertex, "main", StringView("vs"), &m_quadVs},
            {R2D_LABEL("Runtime2D.QuadFS"), rhi::ShaderStage::Fragment, "main", StringView("fs"), &m_quadFs},
            {R2D_LABEL("Runtime2D.MeshVS"), rhi::ShaderStage::Vertex, "main", StringView("vs"), &m_meshVs},
            {R2D_LABEL("Runtime2D.MeshFS"), rhi::ShaderStage::Fragment, "main", StringView("fs"), &m_meshFs},
#elif defined(__EMSCRIPTEN__)
            {R2D_LABEL("Runtime2D.QuadVS"), rhi::ShaderStage::Vertex, "main",
             isNull ? StringView("vs") : StringView(shaders::kQuadVsGlsl), &m_quadVs},
            {R2D_LABEL("Runtime2D.QuadFS"), rhi::ShaderStage::Fragment, "main",
             isNull ? StringView("fs") : StringView(shaders::kQuadFsGlsl), &m_quadFs},
            {R2D_LABEL("Runtime2D.MeshVS"), rhi::ShaderStage::Vertex, "main",
             isNull ? StringView("vs") : StringView(shaders::kMeshVsGlsl), &m_meshVs},
            {R2D_LABEL("Runtime2D.MeshFS"), rhi::ShaderStage::Fragment, "main",
             isNull ? StringView("fs") : StringView(shaders::kMeshFsGlsl), &m_meshFs},
#else
            {R2D_LABEL("Runtime2D.QuadVS"), rhi::ShaderStage::Vertex, isNull ? "main" : "vertexMain",
             isNull ? StringView("vs")
                    : StringView(reinterpret_cast<const char*>(shaders::kQuadVsSpv), shaders::kQuadVsSpvSize),
             &m_quadVs},
            {R2D_LABEL("Runtime2D.QuadFS"), rhi::ShaderStage::Fragment, isNull ? "main" : "fragmentMain",
             isNull ? StringView("fs")
                    : StringView(reinterpret_cast<const char*>(shaders::kQuadFsSpv), shaders::kQuadFsSpvSize),
             &m_quadFs},
            {R2D_LABEL("Runtime2D.MeshVS"), rhi::ShaderStage::Vertex, isNull ? "main" : "vertexMain",
             isNull ? StringView("vs")
                    : StringView(reinterpret_cast<const char*>(shaders::kMeshVsSpv), shaders::kMeshVsSpvSize),
             &m_meshVs},
            {R2D_LABEL("Runtime2D.MeshFS"), rhi::ShaderStage::Fragment, isNull ? "main" : "fragmentMain",
             isNull ? StringView("fs")
                    : StringView(reinterpret_cast<const char*>(shaders::kMeshFsSpv), shaders::kMeshFsSpvSize),
             &m_meshFs},
#endif
        };
        for (uint32_t i = 0u; i < 4u && step.IsOk(); ++i) {
            step = TakeHandle(
                m_device->CreateShaderModule({specs[i].label, specs[i].stage, specs[i].entry, specs[i].code}),
                *specs[i].out);
        }
    }

    // Create the built-in Quad & Mesh pipelines across 5 blend modes using canonical Batcher2D layouts.
    if (step.IsOk() && !packaged) {
        const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
        const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);

        for (uint32_t fam = 0u; fam < 2u && step.IsOk(); ++fam) {
            rhi::RenderPipelineDesc pd{};
            pd.layout = fam == 0u ? m_quadPipeLayout : m_meshPipeLayout;
            pd.vertexShader = fam == 0u ? m_quadVs : m_meshVs;
            pd.fragmentShader = fam == 0u ? m_quadFs : m_meshFs;
            pd.vertexLayout = fam == 0u ? instSpec.Desc() : meshSpec.Desc();
            pd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            pd.primitive.cullMode = rhi::CullMode::None;
            rhi::ColorTargetState target{};
            target.format = m_colorFormat;
            pd.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
            for (uint32_t b = 0u; b < 5u && step.IsOk(); ++b) {
                const BlendSpec& bs = kBlends[b];
                target.blend.enabled = bs.enabled;
                target.blend.color = {bs.srcColor, bs.dstColor, rhi::BlendOp::Add};
                target.blend.alpha = {bs.srcAlpha, bs.dstAlpha, rhi::BlendOp::Add};
                const uint32_t index = b < 2u ? fam * 2u + b : 2u + fam * 3u + b;
                pd.label = R2D_LABEL(BuiltinName(index));
                rhi::RenderPipelineHandle* outPipe = targets.outputs[index];
                step = TakeHandle(m_device->CreateRenderPipeline(pd), *outPipe);
            }
        }
    }

    // Pre-allocate triple-buffered frame ring resources (zero per-frame WaitIdle!).
    for (uint32_t s = 0u; s < kFrameSlots && step.IsOk(); ++s) {
        FrameBuffers& fb = m_slots[s];
        step = EnsureSlotBuffer(fb.instanceBuf, fb.instanceCapBytes, 256u * sizeof(render::Instance2D),
                                rhi::BufferUsage::Vertex, R2D_CSTR("Runtime2D.Instances"));
        if (step.IsOk()) {
            step = EnsureSlotBuffer(fb.meshVertBuf, fb.meshVertCapBytes, 1024u * sizeof(render::Vertex2D),
                                    rhi::BufferUsage::Vertex, R2D_CSTR("Runtime2D.MeshVerts"));
        }
        if (step.IsOk()) {
            step = EnsureSlotBuffer(fb.meshIdx16Buf, fb.meshIdx16CapBytes, 2048u * sizeof(uint16_t),
                                    rhi::BufferUsage::Index, R2D_CSTR("Runtime2D.MeshIdx16"));
        }
        if (step.IsOk()) {
            step = EnsureSlotBuffer(fb.meshIdx32Buf, fb.meshIdx32CapBytes, 1024u * sizeof(uint32_t),
                                    rhi::BufferUsage::Index, R2D_CSTR("Runtime2D.MeshIdx32"));
        }
        if (step.IsOk()) {
            rhi::BufferDesc uboDesc{};
            uboDesc.label = R2D_LABEL("Runtime2D.ViewportUBO");
            uboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            uboDesc.memory = rhi::MemoryType::CPUToGPU;
            uboDesc.size = sizeof(CanvasFrameData);
            step = TakeHandle(m_device->CreateBuffer(uboDesc), fb.viewportUbo);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry vpBind{0u, rhi::BindGroupResource::FromBuffer(fb.viewportUbo, 0u,
                                                                                    sizeof(ViewportUboData))};
            step = TakeHandle(m_device->CreateBindGroup({R2D_LABEL("Runtime2D.ViewportBG"), m_viewportBgl,
                                                         Span<const rhi::BindGroupEntry>(&vpBind, 1u)}),
                              fb.viewportBg);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry worldBind{0u, rhi::BindGroupResource::FromBuffer(
                fb.viewportUbo, offsetof(CanvasFrameData, world), sizeof(ViewportUboData))};
            step = TakeHandle(m_device->CreateBindGroup({R2D_LABEL("Runtime2D.WorldBG"), m_viewportBgl,
                                                         Span<const rhi::BindGroupEntry>(&worldBind, 1u)}),
                              m_impl->worldBg[s]);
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
            step = m_impl->renderPipeline.Initialize(m_allocator, 16u, 128u);
        } else if (step.IsOk()) {
            // Clear stale ResourceStateTracker entries across device generations / RebindDevice!
            step = m_impl->renderPipeline.StateTracker().Initialize(m_allocator, 128u);
        }
        if (step.IsOk() && m_impl->rebuildProjectTexturesFn != nullptr) {
            auto uploadCb = [](void* self, rhi::TextureHandle tex, uint32_t w, uint32_t h,
                               Span<const uint8_t> px) noexcept -> Result<void> {
                return static_cast<Renderer2D*>(self)->UploadTextureRGBA8(tex, w, h, px);
            };
            step = m_impl->rebuildProjectTexturesFn(*m_impl, *m_device, this, uploadCb);
        }
        if (step.IsOk() && !m_impl->passesRegistered) {
            render::IRenderPass* corePasses[2] = {&m_impl->clearPass, &m_impl->batchPass};
            for (uint32_t pi = 0u; pi < 2u && step.IsOk(); ++pi) {
                step = m_impl->renderPipeline.RegisterPass(corePasses[pi]);
            }
            if (step.IsOk()) {
                m_impl->passesRegistered = true;
            }
        }
        if (step.IsOk() && m_impl->registerPostPassesFn != nullptr && !m_impl->postPassesRegistered) {
            step = m_impl->registerPostPassesFn(*m_impl);
        }
        if (step.IsOk()) {
            m_impl->renderPipeline.InvalidatePlanCache();
            ++m_impl->graphResourceVersion;
        }
    }

    if (step.IsOk()) {
        if (m_impl->rebindProjectWarmup != nullptr) {
            step = m_impl->rebindProjectWarmup(*m_impl, *m_device);
        } else {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            step = RebuildPipelineIndexInternal(*m_impl, m_device->GetEpoch());
#else
            m_impl->warmupStats.builtinPipelinesRequired = 4u;
            m_impl->warmupStats.builtinPipelinesCreated = 4u;
            m_impl->warmupStats.deviceEpoch = m_device->GetEpoch();
#endif
        }
    }

    if (step.IsOk()) {
        ++m_deviceGeneration;
        m_impl->lastTelemetry.deviceGeneration = m_deviceGeneration;
    }

    return step;
}

R2D_NOINLINE void Renderer2D::DestroyDeviceResources(bool issueDestroyCalls) noexcept {
    RollbackProjectTextureBatch();
    const bool liveDevice = issueDestroyCalls && m_device != nullptr && !m_device->IsLost();
    if (liveDevice) {
        (void)m_device->WaitIdle();
    }

    if (m_impl != nullptr) {
        if (m_impl->renderPipeline.IsInitialized()) {
            m_impl->renderPipeline.AbortFrameSubmission();
            m_impl->renderPipeline.InvalidatePlanCache();
            m_impl->renderPipeline.StateTracker().Reset();
        }

        // Shutdown BatchFrames2D first so all cached bind groups are retired cleanly (or dropped if lost).
        (void)m_impl->batchFrames.Shutdown();

        // Destroy TD-020 post/blur/capture GPU resources and TD-030 offscreen target GPU ring buffers/bind groups.
        if (m_impl->destroyPostResourcesFn != nullptr) {
            m_impl->destroyPostResourcesFn(*m_impl, m_device, liveDevice, false);
        }
        if (m_impl->destroyOffscreenGpuResourcesFn != nullptr) {
            m_impl->destroyOffscreenGpuResourcesFn(*m_impl, m_device, liveDevice);
        }

        // Clean external cached views, retired external views, project texture handles, and retired sprite views.
        for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
            if (liveDevice && m_impl->externalViews[i].view.IsValid()) {
                (void)m_device->DestroyTextureView(m_impl->externalViews[i].view);
            }
            m_impl->externalViews[i] = Renderer2DImpl::ExternalViewEntry{};
        }
        m_impl->externalViewCount = 0u;
        for (size_t i = 0u; i < m_impl->retiredExternalViews.Size(); ++i) {
            const Renderer2DImpl::RetiredExternalViewEntry& re = m_impl->retiredExternalViews.Data()[i];
            if (liveDevice && re.view.IsValid() && re.deviceEpoch == m_device->GetEpoch()) {
                (void)m_device->DestroyTextureView(re.view);
                ++m_impl->externalViewStats.reclaims;
            }
        }
        m_impl->retiredExternalViews.Clear();
        m_impl->externalViewStats.activeCount = 0u;
        m_impl->externalViewStats.retiredPendingCount = 0u;

        if (m_impl->destroyProjectTexturesFn != nullptr) {
            m_impl->destroyProjectTexturesFn(*m_impl, m_device, liveDevice);
        }

        m_impl->retiredSprites.Clear();

        m_impl->warmupStats.builtinPipelinesCreated = 0u;
        m_impl->warmupStats.pipelineIndexEntries = 0u;
        m_impl->warmupStats.deviceEpoch = 0u;
        m_impl->stagedSprite.active = false;
        m_impl->failedUploadVersion = 0u;
        m_impl->failedUploadSize = 0u;
        m_impl->failedUploadDigest = 0u;
        m_impl->failedUploadHandle = {};
        m_impl->lastSubmittedFrameToken = rhi::SubmissionToken{};

        // All cached bindings were released before retiring the hydrator's owned pairs.
        if (liveDevice && m_impl->spriteHydration) {
            (void)m_impl->spriteHydration->DrainRetired();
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
            if (m_impl != nullptr && m_impl->worldBg[s].IsValid()) {
                (void)m_device->DestroyBindGroup(m_impl->worldBg[s]);
            }
            const rhi::BufferHandle bufs[5] = {fb.viewportUbo, fb.instanceBuf, fb.meshVertBuf, fb.meshIdx16Buf,
                                               fb.meshIdx32Buf};
            for (uint32_t b = 0u; b < 5u; ++b) {
                if (bufs[b].IsValid()) {
                    (void)m_device->DestroyBuffer(bufs[b]);
                }
            }
        }
        if (m_impl != nullptr) {
            m_impl->worldBg[s] = {};
        }
        fb = FrameBuffers{};
    }

    rhi::RenderPipelineHandle* pipes[10] = {
        &m_meshMultiplyPipeline, &m_meshAdditivePipeline, &m_meshOpaquePipeline, &m_meshPremulPipeline,
        &m_meshAlphaPipeline,    &m_quadMultiplyPipeline, &m_quadAdditivePipeline, &m_quadOpaquePipeline,
        &m_quadPremulPipeline,   &m_quadAlphaPipeline,
    };
    rhi::ShaderModuleHandle* shaders[4] = {&m_meshFs, &m_meshVs, &m_quadFs, &m_quadVs};
    rhi::PipelineLayoutHandle* pipeLayouts[2] = {&m_meshPipeLayout, &m_quadPipeLayout};
    rhi::BindGroupLayoutHandle* bgls[3] = {&m_viewportBgl, &m_meshTexBgl, &m_quadTexBgl};
    rhi::SamplerHandle* samplers[2] = {&m_linearSampler, &m_nearestSampler};

    for (auto* pipe : pipes) {
        if (liveDevice && pipe->IsValid()) {
            (void)m_device->DestroyRenderPipeline(*pipe);
        }
        *pipe = {};
    }
    // A live PSO holds module references. Retire all PSOs before releasing the package lease and modules.
    if (m_impl != nullptr && m_impl->shutdownProjectWarmup != nullptr) {
        m_impl->shutdownProjectWarmup(*m_impl, false);
    }
    for (auto* shader : shaders) {
        if (liveDevice && shader->IsValid()) {
            (void)m_device->DestroyShaderModule(*shader);
        }
        *shader = {};
    }
    for (auto* layout : pipeLayouts) {
        if (liveDevice && layout->IsValid()) {
            (void)m_device->DestroyPipelineLayout(*layout);
        }
        *layout = {};
    }
    for (auto* layout : bgls) {
        if (liveDevice && layout->IsValid()) {
            (void)m_device->DestroyBindGroupLayout(*layout);
        }
        *layout = {};
    }
    for (auto* sampler : samplers) {
        if (liveDevice && sampler->IsValid()) {
            (void)m_device->DestroySampler(*sampler);
        }
        *sampler = {};
    }
    if (liveDevice) {
        DestroyOffscreenTarget();
        const rhi::TextureViewHandle tvs[3] = {m_trailView, m_particleView, m_whiteView};
        const rhi::TextureHandle txs[3] = {m_trailTex, m_particleTex, m_whiteTex};
        for (uint32_t i = 0u; i < 3u; ++i) {
            if (tvs[i].IsValid()) {
                (void)m_device->DestroyTextureView(tvs[i]);
            }
            if (txs[i].IsValid()) {
                (void)m_device->DestroyTexture(txs[i]);
            }
        }

        (void)m_device->WaitIdle();
        m_device->CollectGarbage();
    }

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
#if NOVA_R2D_NATIVE_PACKAGE
    if (config.device->GetBackendType() != rhi::BackendType::Null && config.shaderManifestV2.IsEmpty()) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "native shader package required", 60u);
    }
#endif

    m_allocator = config.allocator;
    void* mem = m_allocator.allocate(m_allocator.state, sizeof(Renderer2DImpl), alignof(Renderer2DImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "Renderer2DImpl alloc failed", 3u));
    }
    m_impl = new (mem) Renderer2DImpl(m_allocator);
    m_impl->sessionId = config.sessionId != 0u ? config.sessionId : 1u;
    m_impl->clockContext = config.clockContext;
    m_impl->clockNowNs = config.clockNowNs;
    m_impl->post.modalBackdropBlurEnabled = config.enableModalBackdropBlur;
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
    m_lastFrameDirectTarget = false;
    m_spriteUploadScratch = Array<uint8_t>(m_allocator);
    m_visibilityResults = Array<ActorVisibilityResult>(m_allocator);
    if (!m_visibilityResults.Reserve(kDefaultSceneEntityCapacity) ||
        !m_impl->plannedUploadsScratch.Reserve(16u) || !m_impl->bufferRangesScratch.Reserve(16u) ||
        !m_impl->retiredExternalViews.Reserve(kMaxExternalViewCache * 3u)) {
        Shutdown();
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::OutOfMemory, "renderer working storage reserve failed", 4u));
    }

    Result<void> step = Result<void>::Success();
    if (!config.shaderManifestV2.IsEmpty() || !config.builtinNvsh.IsEmpty()) {
        step = PrepareBuiltins(*m_impl, config);
    }
    if (step.IsOk()) {
        step = CreateDeviceResources();
    }
    if (step.IsErr()) {
        Shutdown();
        return step;
    }
    m_initialized = true;
    return Result<void>::Success();
}

namespace {
// Only the attachment view belongs to this slot. Its parent remains with the
// world owner, and ring buffers keep their original submission tokens.
[[nodiscard]] Result<void> ReleaseAttachmentView(Renderer2DImpl::OffscreenTargetGpuSlot& slot,
                                                  rhi::IDevice* liveDevice) noexcept {
    if (slot.prepared) return MakeRendererError(ErrorCode::InvalidState, "attachment in prepared prefix", 95u);
    if (liveDevice && slot.view.IsValid() && slot.view.DeviceEpoch() == liveDevice->GetEpoch()) {
        const auto dropped = liveDevice->DestroyTextureView(slot.view);
        if (!dropped) return dropped;
    }
    slot.view = {};
    slot.texture = {};
    slot.occupied = false;
    slot.retiring = false;
    return {};
}

void InvalidateAttachment(Renderer2DImpl& impl, Renderer2DImpl::OffscreenTargetGpuSlot& slot,
                          rhi::IDevice* liveDevice) noexcept {
    if (!ReleaseAttachmentView(slot, liveDevice)) {
        slot.retiring = true;
        impl.hasRetiringAttachments = true;
    }
}

void RetryAttachments(Renderer2DImpl& impl, rhi::IDevice& device) noexcept {
    if (!impl.hasRetiringAttachments) return;
    impl.hasRetiringAttachments = false;
    for (uint32_t i = 0u; i < kMaxOffscreenGpuTargets; ++i) {
        auto& slot = impl.offscreenSlots[i];
        if (slot.retiring) InvalidateAttachment(impl, slot, &device);
    }
}
} // namespace

void Renderer2D::InvalidateExternalTextureView(rhi::TextureHandle texture) noexcept {
    if (m_impl == nullptr || !texture.IsValid()) {
        return;
    }
    const bool live = m_device != nullptr && !m_device->IsLost();
    // Attachment-only targets never enter externalViews. A full queue
    // leaves each view owned by its slot until a later frame retries it.
    if (m_impl->destroyOffscreenGpuResourcesFn) {
        for (uint32_t i = 0u; i < kMaxOffscreenGpuTargets; ++i) {
            auto& slot = m_impl->offscreenSlots[i];
            if (slot.occupied && slot.texture == texture) {
                if (slot.prepared) return;
                InvalidateAttachment(*m_impl, slot, live ? m_device : nullptr);
                break;
            }
        }
    }
    (void)m_impl->renderPipeline.StateTracker().UnregisterTexture(texture.value);
    if (m_impl->externalViewCount == 0u) {
        return;
    }
    const uint32_t curEpoch = live ? m_device->GetEpoch() : 0u;
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
        const Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[i];
        if (e.texture == texture && RetireExternalViewEntryInternal(*m_impl, m_device, live, curEpoch, e)) {
            continue;
        }
        if (kept != i) {
            m_impl->externalViews[kept] = e;
        }
        ++kept;
    }
    for (uint32_t i = kept; i < m_impl->externalViewCount; ++i) {
        m_impl->externalViews[i] = Renderer2DImpl::ExternalViewEntry{};
    }
    m_impl->externalViewCount = kept;
    m_impl->externalViewStats.activeCount = kept;
    m_impl->externalViewStats.retiredPendingCount = static_cast<uint32_t>(m_impl->retiredExternalViews.Size());
}

void Renderer2D::InvalidateAllExternalTextureViews() noexcept {
    if (m_impl == nullptr || m_impl->externalViewCount == 0u) {
        return;
    }
    const bool live = m_device != nullptr && !m_device->IsLost();
    const uint32_t curEpoch = live ? m_device->GetEpoch() : 0u;
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
        const auto& e = m_impl->externalViews[i];
        if (!RetireExternalViewEntryInternal(*m_impl, m_device, live, curEpoch, e)) {
            if (kept != i) m_impl->externalViews[kept] = e;
            ++kept;
        }
    }
    for (uint32_t i = kept; i < m_impl->externalViewCount; ++i) m_impl->externalViews[i] = {};
    m_impl->externalViewCount = kept;
    m_impl->externalViewStats.activeCount = kept;
    m_impl->externalViewStats.retiredPendingCount = static_cast<uint32_t>(m_impl->retiredExternalViews.Size());
}

R2D_NOINLINE void Renderer2D::ReclaimRetiredExternalViews() noexcept {
    if (m_impl == nullptr) return;
    const bool live = m_device != nullptr && !m_deviceLost && !m_device->IsLost();
    if (live) RetryAttachments(*m_impl, *m_device);
    if (m_impl->retiredExternalViews.IsEmpty()) return;
    const uint32_t curEpoch = live ? m_device->GetEpoch() : 0u;
    size_t kept = 0u;
    for (size_t i = 0u; i < m_impl->retiredExternalViews.Size(); ++i) {
        const Renderer2DImpl::RetiredExternalViewEntry re = m_impl->retiredExternalViews.Data()[i];
        const bool fenceDone =
            !live || !re.retireToken.IsValid() || re.retireToken.epoch != curEpoch || m_device->IsComplete(re.retireToken);
        if (!fenceDone) {
            if (kept != i) {
                m_impl->retiredExternalViews.Data()[kept] = re;
            }
            ++kept;
            continue;
        }
        if (live && re.view.IsValid() && re.deviceEpoch == curEpoch) {
            InvalidateOffscreenGroups(*m_impl, *m_device, re.view);
            const Result<void> invRes = m_impl->batchFrames.InvalidateView(re.view);
            const Result<void> dstRes = invRes.IsOk() ? m_device->DestroyTextureView(re.view) : invRes;
            if (dstRes.IsErr()) {
                if (kept != i) {
                    m_impl->retiredExternalViews.Data()[kept] = re;
                }
                ++kept;
                continue;
            }
        }
        ++m_impl->externalViewStats.reclaims;
    }
    while (m_impl->retiredExternalViews.Size() > kept) {
        m_impl->retiredExternalViews.PopBack();
    }
    m_impl->externalViewStats.retiredPendingCount = static_cast<uint32_t>(m_impl->retiredExternalViews.Size());
}

void Renderer2D::ReleaseExternalTextureViews() noexcept {
    InvalidateAllExternalTextureViews();
    ReclaimRetiredExternalViews();
    if (m_impl != nullptr) {
        const bool live = m_device != nullptr && !m_deviceLost && !m_device->IsLost();
        for (uint32_t i = 0u; i < kOffscreenBindGroupCacheLimit; ++i) {
            Renderer2DImpl::OffscreenBindGroupEntry& e = m_impl->offscreenBgCache[i];
            if (live) {
                RetireOffscreenGroup(*m_impl, *m_device, e);
            } else {
                e = {};
            }
        }
        for (uint32_t t = 0u; t < kMaxOffscreenGpuTargets; ++t) {
            Renderer2DImpl::OffscreenTargetGpuSlot& s = m_impl->offscreenSlots[t];
            InvalidateAttachment(*m_impl, s, live ? m_device : nullptr);
        }
    }
}

ExternalViewCacheStats Renderer2D::ExternalViewStats() const noexcept {
    if (m_impl == nullptr) {
        return ExternalViewCacheStats{};
    }
    ExternalViewCacheStats stats = m_impl->externalViewStats;
    stats.activeCount = m_impl->externalViewCount;
    stats.retiredPendingCount = static_cast<uint32_t>(m_impl->retiredExternalViews.Size());
    stats.lastGeneration = m_impl->nextExternalViewGen;
    return stats;
}

size_t Renderer2D::TrackedStateResourceCount() const noexcept {
    if (m_impl == nullptr || !m_impl->renderPipeline.IsInitialized()) {
        return 0u;
    }
    const rhi::ResourceStateTracker& tracker = m_impl->renderPipeline.StateTracker();
    return tracker.BufferCount() + tracker.TextureCount();
}

void Renderer2D::OnDeviceLost() noexcept {
    DiscardPreparedOffscreenTargets();
    if (m_impl != nullptr) {
        m_impl->currentMainToken = {};
    }
    if (!m_initialized) {
        return;
    }
    m_deviceLost = true;
    m_readbackPending = false;
    if (m_impl != nullptr) {
        m_impl->post.pendingWorldCapture = false;
        m_impl->post.pendingFullFrameCapture = false;
        m_impl->post.capturedWorldValid = false;
        m_impl->post.capturedFullValid = false;
        if (m_impl->runtimeOnLost != nullptr) {
            m_impl->runtimeOnLost(m_impl->runtimeHookCtx);
        }
    }
    // C07-01 / C22-04 / TD-019: On device loss, NEVER wait on dead GPU signals; invalidate old caches/pipelines/fences immediately.
    presentation::InvalidateAppMaterialRegistryGeneration(this, m_deviceGeneration);
    DestroyDeviceResources(m_device != nullptr && !m_device->IsLost());
    m_device = nullptr;
}

Result<void> Renderer2D::ValidateReplacementDevice(const rhi::IDevice* newDevice) const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 30u));
    }
    if (newDevice == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidArgument, "null newDevice for RebindDevice", 31u));
    }
    if (newDevice->IsLost()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::DeviceLost, "replacement device is already lost", 32u));
    }
    if (m_impl->warmupBuiltins != nullptr) {
        const auto& package = m_impl->projectWarmup->package;
        if (newDevice->GetBackendType() != package.Profile().nvshBackend) {
            return MakeRendererError(ErrorCode::IncompatibleContent, "replacement backend mismatch", 69u);
        }
    }
#if NOVA_R2D_NATIVE_PACKAGE
    else if (newDevice->GetBackendType() != rhi::BackendType::Null) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "native shader package required", 60u);
    }
#endif
    return Result<void>::Success();
}

Result<void> Renderer2D::RebindDevice(rhi::IDevice* newDevice, IReadbackProvider* readbackProvider) noexcept {
    const Result<void> valid = ValidateReplacementDevice(newDevice);
    if (valid.IsErr()) {
        return valid;
    }

    if (m_device != nullptr) {
        presentation::InvalidateAppMaterialRegistryGeneration(this, m_deviceGeneration);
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
    presentation::NotifyAppDeviceRebound(this, m_deviceGeneration, m_device);
    if (m_impl->runtimeOnRebound != nullptr) {
        Result<void> hookRes = m_impl->runtimeOnRebound(m_impl->runtimeHookCtx, m_deviceGeneration, m_device);
        if (hookRes.IsErr()) {
            presentation::InvalidateAppMaterialRegistryGeneration(this, m_deviceGeneration);
            DestroyDeviceResources(m_device != nullptr && !m_device->IsLost());
            m_device = nullptr;
            m_deviceLost = true;
            return hookRes;
        }
    }
    return Result<void>::Success();
}

void Renderer2D::Shutdown() noexcept {
    void* hookCtx = nullptr;
    void (*hookShutdown)(void*) noexcept = nullptr;
    if (m_impl != nullptr) {
        hookCtx = m_impl->runtimeHookCtx;
        hookShutdown = m_impl->runtimeOnShutdown;
        m_impl->runtimeHookCtx = nullptr;
        m_impl->runtimeOnRebound = nullptr;
        m_impl->runtimeOnLost = nullptr;
        m_impl->runtimeOnShutdown = nullptr;
    }
    if (hookShutdown != nullptr) {
        hookShutdown(hookCtx);
    }
    DestroyDeviceResources(m_device != nullptr && !m_device->IsLost());
    if (m_impl != nullptr) {
        m_impl->activeSpriteLease = {};
        m_impl->plannedUploadsScratch.Reset();
        m_impl->bufferRangesScratch.Reset();
        m_impl->retiredExternalViews.Reset();
        if (m_impl->shutdownProjectTexturesFn != nullptr) {
            m_impl->shutdownProjectTexturesFn(m_allocator, m_impl->projectTextures);
            m_impl->projectTextures = nullptr;
        }
        m_impl->retiredSprites.Reset();
        m_impl->offscreenBgPairsScratch.Reset();
        m_impl->offscreenBindingsScratch.Reset();
        m_impl->spriteHydration.Reset();
        m_impl->assetManager.Reset();
        if (m_impl->shutdownProjectWarmup != nullptr) {
            m_impl->shutdownProjectWarmup(*m_impl, true);
        }
        Renderer2DImpl::PostPassSet* postPasses = m_impl->postPasses;
        void (*shutdownPostPasses)(AllocatorContext, Renderer2DImpl::PostPassSet*) noexcept =
            m_impl->shutdownPostPassesFn;
        m_impl->postPasses = nullptr;
        m_impl->blurHPassPtr = nullptr;
        m_impl->blurVPassPtr = nullptr;
        m_impl->postPassesRegistered = false;
        m_impl->~Renderer2DImpl();
        if (shutdownPostPasses != nullptr) {
            shutdownPostPasses(m_allocator, postPasses);
        }
        if (m_allocator.IsValid()) {
            m_allocator.deallocate(m_allocator.state, m_impl, sizeof(Renderer2DImpl), alignof(Renderer2DImpl));
        }
        m_impl = nullptr;
    }
    m_spriteUploadScratch.Reset();
    m_visibilityResults.Reset();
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
    if (m_impl != nullptr) {
        bytes += m_impl->post.blurResidentBytes;
        if (m_impl->projectTextures != nullptr) {
            for (size_t i = 0u; i < m_impl->projectTextures->Size(); ++i) {
                const auto& pt = m_impl->projectTextures->Data()[i];
                if (pt.texture.IsValid()) {
                    bytes += static_cast<uint64_t>(pt.width) * static_cast<uint64_t>(pt.height) * 4u;
                }
            }
        }
    }
    // Triple-buffered GPU ring buffers + viewport UBOs.
    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        bytes += static_cast<uint64_t>(m_slots[s].instanceCapBytes);
        bytes += static_cast<uint64_t>(m_slots[s].meshVertCapBytes);
        bytes += static_cast<uint64_t>(m_slots[s].meshIdx16CapBytes);
        bytes += static_cast<uint64_t>(m_slots[s].meshIdx32CapBytes);
        if (m_slots[s].viewportUbo.IsValid()) {
            bytes += sizeof(CanvasFrameData);
        }
    }
    return bytes;
}

void Renderer2D::AcquireSpriteReaderLease() noexcept {
    if (m_impl != nullptr) {
        ++m_impl->spriteActiveReaders;
        if (m_impl->spriteHydration) {
            m_impl->spriteHydration->AcquireReaderLease();
        }
    }
}

void Renderer2D::ReleaseSpriteReaderLease() noexcept {
    if (m_impl != nullptr && m_impl->spriteActiveReaders > 0u) {
        --m_impl->spriteActiveReaders;
        if (m_impl->spriteHydration) {
            m_impl->spriteHydration->ReleaseReaderLease();
        }
        if (m_impl->spriteActiveReaders == 0u) {
            ReclaimRetiredTextures();
        }
    }
}

R2D_NOINLINE void Renderer2D::ReclaimRetiredTextures() noexcept {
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
        if (e.deviceEpoch == curEpoch && e.view.IsValid()) {
            (void)m_impl->batchFrames.InvalidateView(e.view);
        }
        e.texture = rhi::TextureHandle{};
        e.view = rhi::TextureViewHandle{};
        e.lease = {};
        ++m_impl->spriteReclaimedRetired;
    }
    if (m_impl->spriteHydration) {
        (void)m_impl->spriteHydration->DrainRetired();
    }
    while (m_impl->retiredSprites.Size() > writeIdx) {
        m_impl->retiredSprites.PopBack();
    }
}

bool Renderer2D::TrimAssetCache(AssetTrimReport& report) noexcept {
    if (!m_impl || !m_impl->assetManager || m_impl->spriteActiveReaders || !report.pendingBytes) {
        return false;
    }
    report.requestedBytes = report.pendingBytes;
    report.pendingBytes = 0;
    ++report.passes;
    auto& manager = *m_impl->assetManager;
    report.evictedPayloadBytes = manager.Reclaim(report.requestedBytes);
    report.scannedSlots = static_cast<uint32_t>(manager.LastReclaimStats().visited);
    report.retiredLeaseBytes = manager.InspectMemory().retiredLeaseBytes;
    report.droppedUploadScratchBytes = 0;
    if (report.evictedPayloadBytes < report.requestedBytes && m_spriteUploadScratch.Capacity()) {
        report.droppedUploadScratchBytes = m_spriteUploadScratch.Capacity();
        m_spriteUploadScratch.Reset();
    }
    return true;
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
    const asset::Limits curLimits = m_impl->assetManager->CurrentLimits();
    if (width > 0u && height > 0u && width <= curLimits.maxDimension && height <= curLimits.maxDimension) {
        const uint64_t nrgBytes =
            static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u + asset::kNrg1HeaderBytes;
        if (nrgBytes > curLimits.maxBytes || nrgBytes > curLimits.pendingBytes) {
            return Result<StagedSpriteUploadTicket>::Failure(
                MakeRendererError(ErrorCode::OutOfCapacity, "sprite texture exceeds asset byte limit", 20u));
        }
    }
    const size_t prevScratchCap = m_spriteUploadScratch.Capacity();
    Result<Array<uint8_t>> packed = PackNrg1Texture(m_allocator, width, height, rgbaPixels, &m_spriteUploadScratch);
    if (packed.IsErr()) {
        if (m_spriteUploadScratch.Capacity() > prevScratchCap) {
            m_spriteUploadScratch.Reset();
        }
        return packed.GetError();
    }
    Result<asset::UploadTicket> up = BeginSpriteUpload(*m_impl, packed.Value().AsSpan());
    // Complete copied into the immutable payload. Reuse the packing allocation
    // for the next request without retaining another recovery copy.
    m_spriteUploadScratch = std::move(packed.Value());
    m_spriteUploadScratch.Clear();
    if (up.IsErr()) {
        return up.GetError();
    }

    m_impl->stagedSprite.active = true;
    m_impl->stagedSprite.width = width;
    m_impl->stagedSprite.height = height;
    m_impl->stagedSprite.uploadTicket = up.Value();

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
    Result<void> fin = FinishSpriteUpload(*m_impl, m_impl->stagedSprite.uploadTicket, m_impl->lastSubmittedFrameToken,
                                          newTex, newView, newLease);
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
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 50u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice first", 50u));
    }
    if (m_impl->projectWarmup != nullptr && m_impl->projectWarmup->package.IsLoaded()) {
        return MakeRendererError(ErrorCode::IncompatibleContent, "cannot overlay legacy manifest on v2", 50u);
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

    // All fallible steps, including module creation and the device-recovery
    // copies, use independent ownership. Rejecting a candidate never clears the
    // active module cache or its index. Only rejection counters are cumulative.
    auto staged = MakeUnique<Renderer2DImpl::ProjectWarmupState>(m_allocator, m_allocator);
    auto library = MakeUnique<shader::ShaderLibrary>(m_allocator);
    if (!staged || !library) {
        return MakeRendererError(ErrorCode::OutOfMemory, "warmup candidate allocation failed", 52u);
    }
    const auto initialized = ConfigureWarmupLibrary(*m_impl, *m_device, staged->package, *library);
    if (initialized.IsErr()) {
        return initialized;
    }

    auto& jsonCopy = staged->cachedWarmupManifestJson;
    if (!jsonCopy.TryAssign(manifestJson)) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "manifest json copy failed", 52u));
    }
    auto& bundleCopy = staged->cachedWarmupBundleBytes;
    if (!projectBundleBytes.IsEmpty()) {
        if (!bundleCopy.Reserve(projectBundleBytes.Size())) {
            return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfMemory, "bundle copy failed", 53u));
        }
        for (size_t i = 0u; i < projectBundleBytes.Size(); ++i) {
            (void)bundleCopy.TryPushBack(projectBundleBytes.Data()[i]);
        }
    }

    // 3. Optionally mount and warm project NVSH bundle against the candidate manifest.
    shader::WarmupReport wr{};
    wr.diskCacheCompatible = cacheCompatible;
    wr.diskCacheResetRequired = !cacheCompatible;
    wr.totalEntries = static_cast<uint32_t>(candidate.EntryCount());
    if (!projectBundleBytes.IsEmpty()) {
        Result<shader::MountReport> mounted = library->MountProjectBundle(bundleCopy.AsSpan(), candidate);
        if (mounted.IsErr()) {
            return mounted.GetError();
        }
        Result<shader::WarmupReport> warmed =
            library->WarmupFromManifest(candidate, shader::WarmupTier::Optional, &wr);
        if (warmed.IsErr()) {
            return warmed.GetError();
        }
    }

    staged->activeWarmupManifest = std::move(candidate);
    ShaderWarmupStats stats = m_impl->warmupStats;
    const auto indexed = BuildWarmupIndex(m_allocator, *staged, stats, m_device->GetEpoch());
    if (indexed.IsErr()) {
        return indexed;
    }
    stats.projectManifestLoaded = true;
    stats.diskCacheCompatible = wr.diskCacheCompatible;
    stats.diskCacheResetRequired = wr.diskCacheResetRequired;
    stats.projectEntriesTotal = wr.totalEntries;
    stats.projectEntriesWarmed = wr.succeeded;

    // No allocation or fallible initialization after the old state is retired.
    ShutdownProjectWarmupInternal(*m_impl, true);
    staged->shaderLibrary = library.Release();
    m_impl->projectWarmup = staged.Release();
    m_impl->shutdownProjectWarmup = &ShutdownProjectWarmupInternal;
    m_impl->recordPipelineHit = &RecordBuiltinPipelineHitInternal;
    m_impl->rebindProjectWarmup = &RebindProjectWarmupInternal;
    m_impl->warmupStats = stats;
    return Result<void>::Success();
}

ShaderWarmupStats Renderer2D::LastShaderWarmupStats() const noexcept {
    if (m_impl == nullptr) {
        return ShaderWarmupStats{};
    }
    return m_impl->warmupStats;
}

void Renderer2D::SetRenderGraphFaultMode(RenderGraphFaultMode mode) noexcept {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    if (m_impl != nullptr) {
        m_impl->faultMode = mode;
        if (m_impl->renderPipeline.IsInitialized()) {
            m_impl->renderPipeline.InvalidatePlanCache();
        }
    }
#else
    (void)mode;
#endif
}

RenderGraphFaultMode Renderer2D::GetRenderGraphFaultMode() const noexcept {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    return m_impl != nullptr ? m_impl->faultMode : RenderGraphFaultMode::None;
#else
    return RenderGraphFaultMode::None;
#endif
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
    return ResizeWithCommit(width, height, nullptr, nullptr);
}

Result<void> Renderer2D::ResizeWithCommit(uint32_t width, uint32_t height, ResizeCommit commit,
                                          void* context) noexcept {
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
        return commit ? commit(context) : Result<void>::Success();
    }
    rhi::TextureHandle nextTex{};
    rhi::TextureViewHandle nextView{};
    const bool hadWorldCapture = m_impl && (m_impl->post.capturedWorldValid || m_impl->post.pendingWorldCapture);
    const bool hadFullCapture = m_impl && (m_impl->post.capturedFullValid || m_impl->post.pendingFullFrameCapture);
    if (m_createOffscreenTarget) {
        // P1-01: Atomic offscreen rebuild — create replacement target BEFORE touching or destroying live target.
        Result<void> step = CreateOffscreenTargetHandles(width, height, nextTex, nextView);
        if (step.IsErr()) {
            return step;
        }
        const auto waited = m_device->WaitIdle();
        ++m_waitIdleCalls;
        if (!waited) {
            (void)m_device->RetireOffscreenTexture(nextTex, nextView);
            return waited;
        }
    }
    if (commit) {
        const auto ready = commit(context);
        if (ready.IsErr()) {
            if (nextTex.IsValid()) {
                (void)m_device->RetireOffscreenTexture(nextTex, nextView);
            }
            return ready;
        }
    }
    // Release all post-processing bindings that sample the old final color view first.
    if (m_impl && m_impl->destroyPostResourcesFn) {
        m_impl->destroyPostResourcesFn(*m_impl, m_device, !m_device->IsLost(), false);
    }
    if (m_createOffscreenTarget) {
        DestroyOffscreenTarget();
        m_colorTex = nextTex;
        m_colorView = nextView;
    }
    m_width = width;
    m_height = height;
    m_readbackPending = false;
    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        m_slots[s].uboDirty = true;
    }
    if (m_impl != nullptr) {
        m_impl->post.pendingWorldCapture = false;
        m_impl->post.pendingFullFrameCapture = false;
        if (hadWorldCapture) {
            m_impl->post.capturedWorldStaleByResize = true;
        }
        if (hadFullCapture) {
            m_impl->post.capturedFullStaleByResize = true;
        }
        (void)m_impl->viewport.SetReferenceExtent(m_width, m_height);
        (void)m_impl->viewport.SetRect(0, 0, m_width, m_height);
        (void)m_impl->viewport.SetTargetExtent(rhi::Extent2D{m_width, m_height});
        ++m_impl->graphResourceVersion;
    }
    return Result<void>::Success();
}

namespace {

[[nodiscard]] R2D_NOINLINE Result<void> RebuildProjectTexturesInternal(
    Renderer2DImpl& impl, rhi::IDevice& dev, void* uploadCtx,
    Result<void> (*uploadFn)(void*, rhi::TextureHandle, uint32_t, uint32_t, Span<const uint8_t>) noexcept) noexcept {
    if (impl.projectTextures == nullptr) {
        return Result<void>::Success();
    }
    Result<void> step = Result<void>::Success();
    for (size_t i = 0u; i < impl.projectTextures->Size() && step.IsOk(); ++i) {
        Renderer2DImpl::ProjectTextureEntry& pt = impl.projectTextures->Data()[i];
        step = CreateSampledTextureInternal(dev, R2D_CSTR("Runtime2D.ProjectTex"), pt.width, pt.height, pt.texture,
                                            pt.view);
        if (step.IsOk() && !pt.cachedRgba.IsEmpty()) {
            step = uploadFn(uploadCtx, pt.texture, pt.width, pt.height, pt.cachedRgba.AsSpan());
        }
        if (step.IsOk()) {
            pt.viewGen = ++impl.nextProjectTexViewGen;
        }
    }
    return step;
}

void DropProjectHandles(rhi::IDevice& device, Renderer2DImpl::ProjectTextureEntry& row) noexcept {
    // The same owned pair is used for rollback, hot swap, unload and shutdown.
    // An external view may outlive this renderer. Transfer the pair to the device.
    if (row.texture.IsValid()) {
        const auto transferred = device.RetireTexture(row.texture, row.view);
        if (transferred.IsOk()) {
            row.view = {};
            row.texture = {};
        }
    }
}

R2D_NOINLINE void DestroyProjectTexturesInternal(Renderer2DImpl& impl, rhi::IDevice* device, bool liveDevice) noexcept {
    if (impl.projectTextures == nullptr) {
        return;
    }
    for (size_t i = 0u; i < impl.projectTextures->Size(); ++i) {
        Renderer2DImpl::ProjectTextureEntry& pt = impl.projectTextures->Data()[i];
        if (liveDevice && device != nullptr) {
            DropProjectHandles(*device, pt);
        }
        pt.view = rhi::TextureViewHandle{};
        pt.texture = rhi::TextureHandle{};
    }
}

R2D_NOINLINE void ShutdownProjectTexturesInternal(
    AllocatorContext alloc, Array<Renderer2DImpl::ProjectTextureEntry>* list) noexcept {
    if (list == nullptr) {
        return;
    }
    list->~Array<Renderer2DImpl::ProjectTextureEntry>();
    if (alloc.IsValid()) {
        alloc.deallocate(alloc.state, list, sizeof(Array<Renderer2DImpl::ProjectTextureEntry>),
                         alignof(Array<Renderer2DImpl::ProjectTextureEntry>));
    }
}

[[nodiscard]] R2D_NOINLINE rhi::TextureViewHandle ResolveProjectTextureViewInternal(
    const Renderer2DImpl& impl, rhi::TextureHandle texture) noexcept {
    if (impl.projectTextures == nullptr) {
        return rhi::TextureViewHandle{};
    }
    for (size_t i = 0u; i < impl.projectTextures->Size(); ++i) {
        if (impl.projectTextures->Data()[i].texture == texture && impl.projectTextures->Data()[i].view.IsValid()) {
            return impl.projectTextures->Data()[i].view;
        }
    }
    return rhi::TextureViewHandle{};
}

[[nodiscard]] R2D_NOINLINE Result<void> RegisterProjectTextureViewsInternal(Renderer2DImpl& impl) noexcept {
    if (impl.projectTextures == nullptr) {
        return Result<void>::Success();
    }
    Result<void> r = Result<void>::Success();
    for (size_t i = 0u; i < impl.projectTextures->Size() && r.IsOk(); ++i) {
        const Renderer2DImpl::ProjectTextureEntry& pt = impl.projectTextures->Data()[i];
        if (pt.texture.IsValid() && pt.view.IsValid()) {
            r = impl.batchFrames.RegisterView(pt.texture, pt.view, pt.viewGen);
        }
    }
    return r;
}

R2D_NOINLINE void SeedProjectTexturesInternal(Renderer2DImpl& impl, rhi::IDevice& device) noexcept {
    if (impl.projectTextures == nullptr) {
        return;
    }
    for (size_t i = 0u; i < impl.projectTextures->Size(); ++i) {
        SeedTextureInTracker(impl, device, impl.projectTextures->Data()[i].texture);
    }
}

void InstallProjectTextureHooks(Renderer2DImpl& impl) noexcept {
    impl.rebuildProjectTexturesFn = &RebuildProjectTexturesInternal;
    impl.destroyProjectTexturesFn = &DestroyProjectTexturesInternal;
    impl.shutdownProjectTexturesFn = &ShutdownProjectTexturesInternal;
    impl.resolveProjectTextureViewFn = &ResolveProjectTextureViewInternal;
    impl.registerProjectTextureViewsFn = &RegisterProjectTextureViewsInternal;
    impl.seedProjectTexturesFn = &SeedProjectTexturesInternal;
}

size_t ProjectTextureIndex(const Renderer2DImpl& impl, uint64_t assetId) noexcept {
    if (impl.projectTextures) {
        for (size_t i = 0; i < impl.projectTextures->Size(); ++i) {
            if (impl.projectTextures->Data()[i].assetId == assetId) return i;
        }
    }
    return kMaxProjectTextures;
}

} // namespace

Result<void> Renderer2D::BeginProjectTextureBatch() noexcept {
    if (!m_initialized || !m_impl || m_impl->textureBatch || m_impl->prefixCount != 0u) {
        return MakeRendererError(ErrorCode::InvalidState, "project texture batch unavailable", 20u);
    }
    auto batch = MakeUnique<Renderer2DImpl::ProjectTextureBatch>(m_allocator);
    if (!batch) {
        return MakeRendererError(ErrorCode::OutOfMemory, "project texture batch OOM", 23u);
    }
    batch->next = MakeUnique<Array<Renderer2DImpl::ProjectTextureEntry>>(m_allocator, m_allocator);
    if (!batch->next || !batch->next->Reserve(kMaxProjectTextures)) {
        return MakeRendererError(ErrorCode::OutOfMemory, "project texture table OOM", 23u);
    }
    batch->finalCount = ProjectTextureCount();
    m_impl->textureBatch = std::move(batch);
    return Result<void>::Success();
}

Result<rhi::TextureHandle> Renderer2D::PrepareProjectTextureRGBA8(
    uint64_t assetId, uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels, bool premultiplied) noexcept {
    if (!m_impl || !m_impl->textureBatch || m_impl->textureBatch->rejected) {
        return MakeRendererError(ErrorCode::InvalidState, "no active project texture batch", 20u);
    }
    auto& batch = *m_impl->textureBatch;
    batch.rejected = true;
    if (!m_device || m_deviceLost || m_device->IsLost()) {
        return MakeRendererError(ErrorCode::DeviceLost, "project texture device lost", 20u);
    }
    if (assetId == 0u || width == 0u || height == 0u || width > 4096u || height > 4096u ||
        !rgbaPixels.Data() || rgbaPixels.Size() != static_cast<uint64_t>(width) * height * 4u) {
        return MakeRendererError(ErrorCode::InvalidArgument, "invalid project texture", 21u);
    }
    const size_t index = ProjectTextureIndex(*m_impl, assetId);
    if (index < kMaxProjectTextures && batch.touched[index]) {
        return MakeRendererError(ErrorCode::DuplicateKey, "duplicate project texture change", 21u);
    }
    if (index == kMaxProjectTextures) {
        for (const auto& candidate : batch.next->AsSpan()) {
            if (candidate.assetId == assetId) {
                return MakeRendererError(ErrorCode::DuplicateKey, "duplicate project texture change", 21u);
            }
        }
        if (batch.finalCount == kMaxProjectTextures) {
            return MakeRendererError(ErrorCode::OutOfCapacity, "project texture registry full", 23u);
        }
    }
    Renderer2DImpl::ProjectTextureEntry candidate(m_allocator);
    candidate.assetId = assetId;
    candidate.width = width;
    candidate.height = height;
    candidate.premultiplied = premultiplied;
    if (!candidate.cachedRgba.Reserve(rgbaPixels.Size())) {
        return MakeRendererError(ErrorCode::OutOfMemory, "project texture CPU copy OOM", 24u);
    }
    for (uint8_t byte : rgbaPixels) {
        (void)candidate.cachedRgba.TryPushBack(byte);
    }
    // Keep ownership in next even when creating a view or uploading fails.
    // No view registration or graph mutation is allowed during preparation.
    if (!batch.next->TryPushBack(std::move(candidate))) {
        return MakeRendererError(ErrorCode::OutOfCapacity, "project texture candidate full", 25u);
    }
    auto& row = batch.next->Data()[batch.next->Size() - 1u];
    auto step = CreateSampledTextureInternal(*m_device, R2D_CSTR("Runtime2D.ProjectTex"),
                                             width, height, row.texture, row.view);
    if (step) {
        step = UploadTextureRGBA8(row.texture, width, height, row.cachedRgba.AsSpan());
    }
    if (!step) return step.GetError();
    if (index < kMaxProjectTextures) batch.touched[index] = true;
    else ++batch.finalCount;
    batch.changed = true;
    batch.rejected = false;
    return row.texture;
}

Result<void> Renderer2D::PrepareProjectTextureRemoval(uint64_t assetId) noexcept {
    if (!m_impl || !m_impl->textureBatch || m_impl->textureBatch->rejected) {
        return MakeRendererError(ErrorCode::InvalidState, "no active project texture batch", 20u);
    }
    auto& batch = *m_impl->textureBatch;
    batch.rejected = true;
    const size_t index = ProjectTextureIndex(*m_impl, assetId);
    if (index == kMaxProjectTextures) {
        for (const auto& candidate : batch.next->AsSpan()) {
            if (candidate.assetId == assetId) {
                return MakeRendererError(ErrorCode::DuplicateKey, "duplicate project texture change", 26u);
            }
        }
        return MakeRendererError(ErrorCode::NotFound, "project texture assetId not found", 26u);
    }
    if (batch.touched[index]) {
        return MakeRendererError(ErrorCode::DuplicateKey, "duplicate project texture change", 26u);
    }
    batch.touched[index] = true;
    --batch.finalCount;
    batch.changed = true;
    batch.rejected = false;
    return Result<void>::Success();
}

void Renderer2D::RollbackProjectTextureBatch() noexcept {
    if (!m_impl || !m_impl->textureBatch) return;
    auto batch = std::move(m_impl->textureBatch);
    if (m_device && !m_device->IsLost()) {
        for (auto& row : batch->next->AsSpan()) DropProjectHandles(*m_device, row);
        m_device->Poll();
    }
}

void Renderer2D::CommitProjectTextureBatch() noexcept {
    if (!m_impl || !m_impl->textureBatch) return;
    if (m_impl->textureBatch->rejected || !m_impl->textureBatch->changed) {
        RollbackProjectTextureBatch();
        return;
    }
    auto batch = std::move(m_impl->textureBatch);
    auto* previous = m_impl->projectTextures;
    for (auto& row : batch->next->AsSpan()) row.viewGen = ++m_impl->nextProjectTexViewGen;
    // finalCount was checked on every insertion. Space for all retained entries
    // was reserved at Begin, and ownership transfer does not copy RGBA payloads.
    if (previous) {
        for (size_t i = 0; i < previous->Size(); ++i) {
            if (!batch->touched[i]) {
                (void)batch->next->TryPushBack(std::move(previous->Data()[i]));
            }
        }
    }
    m_impl->projectTextures = batch->next.Release();
    InstallProjectTextureHooks(*m_impl);
    ++m_impl->graphResourceVersion;
    if (previous && m_device && !m_device->IsLost()) {
        for (size_t i = 0; i < previous->Size(); ++i) {
            if (!batch->touched[i]) continue;
            auto& old = previous->Data()[i];
            InvalidateExternalTextureView(old.texture);
            if (old.view.IsValid()) {
                (void)m_impl->batchFrames.InvalidateView(old.view);
                InvalidateOffscreenGroups(*m_impl, *m_device, old.view);
            }
            DropProjectHandles(*m_device, old);
        }
        m_device->Poll();
        RetryOffscreenGroups(*m_impl, *m_device);
    }
    ShutdownProjectTexturesInternal(m_allocator, previous);
}

Result<void> Renderer2D::RegisterProjectTextureRGBA8(uint64_t assetId, uint32_t width, uint32_t height,
                                                     Span<const uint8_t> rgbaPixels, bool premultiplied) noexcept {
    const auto begin = BeginProjectTextureBatch();
    if (!begin) return begin;
    const auto prepared = PrepareProjectTextureRGBA8(assetId, width, height, rgbaPixels, premultiplied);
    if (!prepared) {
        RollbackProjectTextureBatch();
        return prepared.GetError();
    }
    CommitProjectTextureBatch();
    return Result<void>::Success();
}

Result<void> Renderer2D::UnregisterProjectTexture(uint64_t assetId) noexcept {
    const auto begin = BeginProjectTextureBatch();
    if (!begin) return begin;
    const auto removed = PrepareProjectTextureRemoval(assetId);
    if (!removed) {
        RollbackProjectTextureBatch();
        return removed;
    }
    CommitProjectTextureBatch();
    return Result<void>::Success();
}

bool Renderer2D::ProjectTextureAt(uint32_t index, uint64_t& assetId, uint32_t& width, uint32_t& height,
                                  rhi::TextureHandle& texture) const noexcept {
    if (index >= ProjectTextureCount()) return false;
    const auto& pt = m_impl->projectTextures->Data()[index];
    assetId = pt.assetId;
    width = pt.width;
    height = pt.height;
    texture = pt.texture;
    return true;
}

rhi::TextureHandle Renderer2D::ResolveProjectTexture(uint64_t assetId) const noexcept {
    if (m_impl == nullptr || m_impl->projectTextures == nullptr || assetId == 0u) {
        return rhi::TextureHandle{};
    }
    for (size_t i = 0u; i < m_impl->projectTextures->Size(); ++i) {
        if (m_impl->projectTextures->Data()[i].assetId == assetId) {
            return m_impl->projectTextures->Data()[i].texture;
        }
    }
    return rhi::TextureHandle{};
}

bool Renderer2D::IsProjectTexturePremultiplied(uint64_t assetId) const noexcept {
    if (m_impl == nullptr || m_impl->projectTextures == nullptr || assetId == 0u) {
        return false;
    }
    for (size_t i = 0u; i < m_impl->projectTextures->Size(); ++i) {
        if (m_impl->projectTextures->Data()[i].assetId == assetId) {
            return m_impl->projectTextures->Data()[i].premultiplied;
        }
    }
    return false;
}

uint32_t Renderer2D::ProjectTextureCount() const noexcept {
    return (m_impl != nullptr && m_impl->projectTextures != nullptr)
               ? static_cast<uint32_t>(m_impl->projectTextures->Size())
               : 0u;
}

void Renderer2D::ApplyJobVisibilityResults(Span<const ActorVisibilityResult> results,
                                           uint64_t visibilityHash) noexcept {
    const uint32_t count = static_cast<uint32_t>(results.Size());
    m_visibilityResults.Clear();
    m_visibilityCount = 0u;
    m_jobVisibleSprites = 0u;
    m_jobCulledSprites = 0u;
    m_visibilityHash = visibilityHash;
    if (count > 0u && m_visibilityResults.Reserve(count)) {
        for (uint32_t i = 0u; i < count; ++i) {
            const ActorVisibilityResult& r = results.Data()[i];
            if (!m_visibilityResults.TryPushBack(r)) {
                break;
            }
            if (r.active) {
                if (r.visible) {
                    ++m_jobVisibleSprites;
                } else {
                    ++m_jobCulledSprites;
                }
            }
        }
        m_visibilityCount = static_cast<uint32_t>(m_visibilityResults.Size());
    }
    m_hasJobVisibility = true;
}

uint32_t Renderer2D::FilterVisibleBindings(Span<const render::FrozenSpriteRecord> candidates,
                                           Span<const uint32_t> candidateActorIndices,
                                           Span<render::FrozenSpriteRecord> outVisible) noexcept {
    uint32_t outCount = 0u;
    uint32_t visibleCount = 0u;
    uint32_t culledCount = 0u;
    const size_t n = candidates.Size();
    for (size_t i = 0u; i < n; ++i) {
        bool isVisible = candidates.Data()[i].visual.visible;
        if (isVisible && m_hasJobVisibility && i < candidateActorIndices.Size()) {
            const uint32_t actorIdx = candidateActorIndices.Data()[i];
            if (actorIdx < m_visibilityCount && m_visibilityResults.Data()[actorIdx].active) {
                isVisible = m_visibilityResults.Data()[actorIdx].visible;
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

R2D_NOINLINE Result<rhi::TextureViewHandle> Renderer2D::ResolveViewForFrame(rhi::TextureHandle texture,
                                                                            bool* outNewlyCreated) noexcept {
    if (outNewlyCreated != nullptr) {
        *outNewlyCreated = false;
    }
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
        if (m_impl->resolveProjectTextureViewFn != nullptr) {
            const rhi::TextureViewHandle ptView = m_impl->resolveProjectTextureViewFn(*m_impl, texture);
            if (ptView.IsValid()) {
                return Result<rhi::TextureViewHandle>::Success(ptView);
            }
        }
        if (m_impl->textureBatch) {
            for (const auto& candidate : m_impl->textureBatch->next->AsSpan()) {
                if (candidate.texture == texture) {
                    return MakeRendererError(ErrorCode::InvalidState, "project texture not committed", 3u);
                }
            }
        }
        const uint64_t currentFrame = static_cast<uint64_t>(m_impl->graphFrameIndex) + 1u;
        for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
            if (m_impl->externalViews[i].texture == texture &&
                m_impl->externalViews[i].deviceGeneration == m_deviceGeneration) {
                m_impl->externalViews[i].lastUsedFrame = currentFrame;
                ++m_impl->externalViewStats.hits;
                return Result<rhi::TextureViewHandle>::Success(m_impl->externalViews[i].view);
            }
        }
        // Evict least-recently-used cached external view if cache is full (never evict a view
        // already pinned by the current frame; retire behind GPU fence via RHI deferred deletion).
        if (m_impl->externalViewCount >= kMaxExternalViewCache) {
            uint32_t victimIdx = kMaxExternalViewCache;
            uint64_t oldestFrame = UINT64_MAX;
            for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
                if (m_impl->externalViews[i].lastUsedFrame < currentFrame &&
                    m_impl->externalViews[i].lastUsedFrame < oldestFrame) {
                    oldestFrame = m_impl->externalViews[i].lastUsedFrame;
                    victimIdx = i;
                }
            }
            if (victimIdx >= kMaxExternalViewCache) {
                return Result<rhi::TextureViewHandle>::Failure(
                    MakeRendererError(ErrorCode::OutOfCapacity, "external texture view cache full in current frame", 3u));
            }
            if (m_impl->retiredExternalViews.Size() >= m_impl->retiredExternalViews.Capacity()) {
                const size_t nextCap =
                    m_impl->retiredExternalViews.Capacity() > 0u ? (m_impl->retiredExternalViews.Capacity() * 2u) : 16u;
                if (!m_impl->retiredExternalViews.Reserve(nextCap)) {
                    return Result<rhi::TextureViewHandle>::Failure(
                        MakeRendererError(ErrorCode::OutOfMemory, "retired external view queue OOM", 3u));
                }
            }
            const Renderer2DImpl::ExternalViewEntry victim = m_impl->externalViews[victimIdx];
            if (victim.texture.IsValid()) {
                (void)m_impl->renderPipeline.StateTracker().UnregisterTexture(victim.texture.value);
            }
            if (victim.view.IsValid()) {
                const Result<void> invRes = m_impl->batchFrames.InvalidateView(victim.view);
                ++m_impl->externalViewStats.invalidations;
                const uint32_t curEpoch = m_device->GetEpoch();
                const bool inFlight = victim.lastUsedToken.IsValid() && victim.lastUsedToken.epoch == curEpoch &&
                                      !m_device->IsComplete(victim.lastUsedToken);
                const bool destroyedNow = invRes.IsOk() && m_device->DestroyTextureView(victim.view).IsOk();
                if (!destroyedNow) {
                    // Mid-frame LRU eviction: BatchFrames2D is active, so defer InvalidateView + DestroyTextureView
                    // until immediately after EndFrame() / next ReclaimRetiredExternalViews().
                    Renderer2DImpl::RetiredExternalViewEntry re{victim.view, victim.lastUsedToken, curEpoch};
                    (void)m_impl->retiredExternalViews.TryPushBack(re);
                } else if (inFlight) {
                    Renderer2DImpl::RetiredExternalViewEntry re{rhi::TextureViewHandle{}, victim.lastUsedToken, curEpoch};
                    if (!m_impl->retiredExternalViews.TryPushBack(re)) {
                        ++m_impl->externalViewStats.reclaims;
                    }
                } else {
                    ++m_impl->externalViewStats.reclaims;
                }
            }
            m_impl->externalViews[victimIdx] = m_impl->externalViews[m_impl->externalViewCount - 1u];
            m_impl->externalViews[m_impl->externalViewCount - 1u] = Renderer2DImpl::ExternalViewEntry{};
            --m_impl->externalViewCount;
        }
        rhi::TextureViewDesc tvd{};
        tvd.label = R2D_LABEL("Runtime2D.ExternalView");
        Result<rhi::TextureViewHandle> created = m_device->CreateTextureView(texture, tvd);
        if (created.IsErr()) {
            return created.GetError();
        }
        Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[m_impl->externalViewCount++];
        e.texture = texture;
        e.view = created.Value();
        e.generation = ++m_impl->nextExternalViewGen;
        e.deviceGeneration = m_deviceGeneration;
        e.lastUsedToken = rhi::SubmissionToken{};
        e.lastUsedFrame = currentFrame;
        ++m_impl->externalViewStats.creates;
        m_impl->externalViewStats.activeCount = m_impl->externalViewCount;
        m_impl->externalViewStats.lastGeneration = e.generation;
        if (outNewlyCreated != nullptr) {
            *outNewlyCreated = true;
        }
        return Result<rhi::TextureViewHandle>::Success(e.view);
    }
    return Result<rhi::TextureViewHandle>::Failure(MakeRendererError(ErrorCode::InvalidState, "impl missing", 3u));
}

Result<void> Renderer2D::MarkExternalColorTarget(rhi::TextureHandle texture) noexcept {
    return MarkColorTargetImpl(texture, 0u);
}

Result<void> Renderer2D::MarkLiveVfxColorTarget(rhi::TextureHandle texture, uint32_t sampledSide) noexcept {
    if (!sampledSide) {
        return MakeRendererError(ErrorCode::InvalidArgument, "missing effect texture extent", 96u);
    }
    return MarkColorTargetImpl(texture, sampledSide);
}

Result<void> Renderer2D::MarkColorTargetImpl(rhi::TextureHandle texture, uint32_t sampledSide) noexcept {
    if (!m_initialized || m_impl == nullptr || m_device == nullptr || m_deviceLost || m_device->IsLost()) {
        return MakeRendererError(ErrorCode::InvalidState, "renderer cannot import color attachment", 95u);
    }
    const auto desc = m_device->GetTextureDesc(texture);
    if (!desc) {
        return desc.GetError();
    }
    if (sampledSide != 0u) {
        const auto& td = desc.Value();
        if (texture == m_colorTex || td.dimension != rhi::TextureDimension::Dim2D ||
            td.extent.width != sampledSide || td.extent.height != sampledSide ||
            td.arrayLayers != 1u || td.sampleCount != 1u ||
            !rhi::HasUsage(td.usage, rhi::TextureUsage::Sampled) || rhi::HasUsage(td.usage, rhi::TextureUsage::Present)) {
            return MakeRendererError(ErrorCode::InvalidState, "invalid sampled effect target", 96u);
        }
    }
    if (!rhi::HasUsage(desc.Value().usage, rhi::TextureUsage::ColorAttachment) ||
        !m_device->IsTextureSubresourceWritten(texture, 0u, 0u, rhi::TextureAspect::Color)) {
        return MakeRendererError(ErrorCode::InvalidState, "external color attachment not initialized", 96u);
    }
    auto& tracker = m_impl->renderPipeline.StateTracker();
    if (!tracker.HasResource(rhi::ResourceKind::Texture, texture.value)) {
        const auto registered = tracker.RegisterTexture(texture.value, desc.Value());
        if (!registered) {
            return registered.GetError();
        }
    }
    return tracker.MarkExternalTextureRegionWritten(
        texture, 0u, 0u, rhi::TextureAspect::Color, rhi::Origin3D{},
        rhi::Extent3D{desc.Value().extent.width, desc.Value().extent.height, 1u},
        rhi::ResourceLayout::ColorAttachment, true);
}

[[nodiscard]] R2D_NOINLINE Result<void> CompileBatcherForFrameInternal(
    Renderer2DImpl& impl, const render::Graphics2D& graphics, render::Batcher2D& batcher,
    const render::BatcherConfig& bcfg) noexcept {
    const Span<const render::DrawItem2D> items = graphics.Items();
    if (!impl.worldYSortEnabled || items.IsEmpty()) {
        return batcher.Compile(graphics, bcfg);
    }

    if (!impl.worldSortingDomain.IsInitialized()) {
        const size_t initialItems = items.Size() > 256u ? items.Size() : 256u;
        Result<void> initRes = impl.worldSortingDomain.Initialize(impl.allocator, 32u, initialItems);
        if (initRes.IsErr()) {
            return initRes;
        }
    }

    // Group items by canonical (viewportId, canvasOrder, canvasCreateOrder, canvasId) so
    // world canvases use deterministic QuantizedYSort while ScreenCanvas UI preserves
    // exact ScreenCanvasPaintOrder.
    struct CanvasBucket {
        uint16_t viewportId = 0u;
        int32_t canvasOrder = 0;
        uint32_t canvasCreateOrder = 0u;
        uint16_t canvasId = 0u;
        uint32_t groupId = 0u;
        bool isScreenCanvas = false;
    };

    constexpr size_t kMaxInlineBuckets = 32u;
    CanvasBucket buckets[kMaxInlineBuckets]{};
    size_t bucketCount = 0u;

    auto findBucket = [&](const render::DrawItem2D& it) noexcept -> int32_t {
        for (size_t b = 0u; b < bucketCount; ++b) {
            if (buckets[b].viewportId == it.batchKey.viewportId && buckets[b].canvasOrder == it.canvasOrder &&
                buckets[b].canvasCreateOrder == it.canvasCreateOrder && buckets[b].canvasId == it.batchKey.canvasId) {
                return static_cast<int32_t>(b);
            }
        }
        return -1;
    };

    for (size_t i = 0u; i < items.Size(); ++i) {
        const render::DrawItem2D& it = items[i];
        if (findBucket(it) >= 0) {
            continue;
        }
        if (bucketCount >= kMaxInlineBuckets) {
            return MakeRendererError(ErrorCode::OutOfCapacity, "too many canvas buckets for QuantizedYSort", 75u);
        }
        CanvasBucket& nb = buckets[bucketCount++];
        nb.viewportId = it.batchKey.viewportId;
        nb.canvasOrder = it.canvasOrder;
        nb.canvasCreateOrder = it.canvasCreateOrder;
        nb.canvasId = it.batchKey.canvasId;
        nb.isScreenCanvas = (impl.screenCanvasId != 0u && nb.canvasId == impl.screenCanvasId) ||
                            (nb.canvasOrder >= render::kScreenCanvasDefaultOrder);
    }

    for (size_t i = 1u; i < bucketCount; ++i) {
        const CanvasBucket key = buckets[i];
        size_t j = i;
        while (j > 0u) {
            const CanvasBucket& prev = buckets[j - 1u];
            bool less = false;
            if (key.viewportId != prev.viewportId) {
                less = key.viewportId < prev.viewportId;
            } else if (key.canvasOrder != prev.canvasOrder) {
                less = key.canvasOrder < prev.canvasOrder;
            } else if (key.canvasCreateOrder != prev.canvasCreateOrder) {
                less = key.canvasCreateOrder < prev.canvasCreateOrder;
            } else {
                less = key.canvasId < prev.canvasId;
            }
            if (!less) {
                break;
            }
            buckets[j] = buckets[j - 1u];
            --j;
        }
        buckets[j] = key;
    }

    impl.worldSortGroupsScratch.Clear();
    if (impl.worldSortGroupsScratch.Capacity() < bucketCount && !impl.worldSortGroupsScratch.Reserve(bucketCount)) {
        return MakeRendererError(ErrorCode::OutOfMemory, "QuantizedYSort group scratch reserve failed", 76u);
    }
    for (size_t b = 0u; b < bucketCount; ++b) {
        buckets[b].groupId = static_cast<uint32_t>(b + 1u);
        render::SortingGroupNode2D grp{};
        grp.groupId = buckets[b].groupId;
        grp.parentGroupId = 0u;
        grp.sortingLayer = 0;
        grp.orderInLayer = 0;
        grp.childSortMode = buckets[b].isScreenCanvas ? render::SortingMode2D::ScreenCanvasPaintOrder
                                                      : render::SortingMode2D::QuantizedYSort;
        grp.childYSortRange = impl.worldYSortRange;
        grp.sourceOrder = render::SourceOrderKey2D{static_cast<uint64_t>(b + 1u), 0u, 0u};
        grp.enabled = true;
        (void)impl.worldSortGroupsScratch.TryPushBack(grp);
    }

    impl.worldSortLeavesScratch.Clear();
    if (impl.worldSortLeavesScratch.Capacity() < items.Size() && !impl.worldSortLeavesScratch.Reserve(items.Size())) {
        return MakeRendererError(ErrorCode::OutOfMemory, "QuantizedYSort leaf scratch reserve failed", 77u);
    }
    for (size_t i = 0u; i < items.Size(); ++i) {
        const render::DrawItem2D& it = items[i];
        const int32_t bIdx = findBucket(it);
        render::SortingLeafItem2D leaf{};
        leaf.itemIndex = static_cast<uint32_t>(i);
        leaf.parentGroupId = (bIdx >= 0) ? buckets[static_cast<size_t>(bIdx)].groupId : 0u;
        leaf.sortingLayer = it.sortingLayer;
        leaf.orderInLayer = it.zIndex;
        leaf.anchorPos = Vec2(0.0f, it.sortY);
        leaf.zDepth = it.zDepth;
        leaf.sourceOrder = render::SourceOrderKey2D{
            it.stableOrder,
            (it.componentLocalOrder << 16u) | (it.partOrder & 0xFFFFu),
            static_cast<uint32_t>(i),
        };
        leaf.explicitClipChainId = it.batchKey.clipStateId;
        leaf.maskInteraction = it.maskInteraction;
        leaf.isOpaque = it.isOpaque;
        leaf.visible = true;
        (void)impl.worldSortLeavesScratch.TryPushBack(leaf);
    }

    render::SortingDomainDesc2D domainDesc{};
    domainDesc.canvasId = buckets[0].canvasId;
    domainDesc.viewportId = buckets[0].viewportId;
    domainDesc.canvasOrder = buckets[0].canvasOrder;
    domainDesc.canvasCreateOrder = buckets[0].canvasCreateOrder;
    domainDesc.rootSortMode = render::SortingMode2D::NormalPainterOrder;
    domainDesc.rootYSortRange = impl.worldYSortRange;
    domainDesc.hasDepthAttachment = bcfg.hasDepthAttachment;
    domainDesc.screenCanvasUI = false;

    Result<void> planRes = impl.worldSortingDomain.BuildPlan(
        domainDesc, impl.worldSortGroupsScratch.AsSpan(), impl.worldSortLeavesScratch.AsSpan());
    if (planRes.IsErr()) {
        return planRes;
    }
    return batcher.CompileOrdered(graphics, impl.worldSortingDomain.View(), bcfg);
}

rhi::SubmissionToken Renderer2D::LastSubmissionToken() const noexcept {
    return m_impl != nullptr ? m_impl->currentMainToken : rhi::SubmissionToken{};
}

Result<void> Renderer2D::RenderFrame(const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                     rhi::ColorF clearColor, RenderFrameStats* outStats,
                                     rhi::TextureViewHandle overrideColorView,
                                     Result<void> (*beforeUpload)(void*) noexcept, void* prepareCtx) noexcept {
    if (m_impl != nullptr) {
        m_impl->currentMainToken = {};
        if (m_impl->prefixCount != 0u && (beforeUpload == nullptr || m_impl->submittedPrefix != 0u)) {
            return MakeRendererError(ErrorCode::InvalidState, "invalid offscreen submission sequence", 87u);
        }
    }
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
    RetryOffscreenGroups(*m_impl, *m_device);
    ReclaimRetiredTextures();
    ReclaimRetiredExternalViews();

    // Sweep stale external texture views (e.g., retired UI glyph pages whose textures were destroyed by owner)
    // BEFORE BatchFrames2D::BeginFrame, retiring any still-in-flight views behind their GPU fence token.
    SweepStaleExternalViewsInternal(*m_impl, m_device, m_deviceGeneration);

    const uint64_t encodeStartNs = m_impl->SampleClockNs();

    // Step 1: Compile painter-ordered (or deterministic QuantizedYSort) Batcher2D batches.
    render::BatcherConfig bcfg{};
    bcfg.maxTextureSlots = m_maxTextureSlots;
    bcfg.uploadChunkBytes = 2u * 1024u * 1024u;
    Result<void> step = CompileBatcherForFrameInternal(*m_impl, graphics, batcher, bcfg);
    if (step.IsErr()) {
        return step;
    }

    const Span<const render::DrawBatch2D> batches = batcher.Batches();

    // Step 2: Acquire a genuinely FREE GPU frame slot (G13 fix: NEVER overwrite an in-flight slot!).
    const uint32_t curEpochForSlot = m_device->GetEpoch();
    uint32_t freeSlotFallback = kFrameSlots;
    for (uint32_t s = 0u; s < kFrameSlots; ++s) {
        const rhi::SubmissionToken tok = m_slots[s].inFlightToken;
        if (!tok.IsValid() || tok.epoch != curEpochForSlot || m_device->IsComplete(tok)) {
            freeSlotFallback = s;
            break;
        }
    }
    if (freeSlotFallback >= kFrameSlots) {
        return RejectBusyFrameSlotInternal(
            *m_impl, true, m_waitIdleCalls, m_readbackCount, outStats,
            MakeRendererError(ErrorCode::OutOfCapacity, "all triple-buffered GPU frame slots are in flight", 6u));
    }

    const size_t batchCap = batches.Size() > 0u ? batches.Size() : 1u;
    const size_t viewCap = 8u + static_cast<size_t>(kMaxExternalViewCache) * 2u + kMaxProjectTextures;
    Result<uint32_t> slotRes = m_impl->batchFrames.BeginFrame(batchCap, viewCap);
    if (slotRes.IsErr()) {
        return RejectBusyFrameSlotInternal(*m_impl, false, m_waitIdleCalls, m_readbackCount, outStats,
                                           slotRes.GetError());
    }
    // BatchFrames2D rotates its own CPU arenas. Reuse the first fence-complete
    // GPU slot so the graph can retain its plan when buffer handles are stable.
    const uint32_t slotIdx = freeSlotFallback;
    FrameBuffers& slot = m_slots[slotIdx];
    m_frameCursor = slotIdx + 1u;

    // Step 3: Register core + project + cached external texture views in BatchFrames2D.
    const rhi::TextureHandle coreTexs[4] = {m_whiteTex, m_spriteAtlasTex, m_particleTex, m_trailTex};
    const rhi::TextureViewHandle coreViews[4] = {m_whiteView, m_spriteAtlasView, m_particleView, m_trailView};
    const uint64_t coreGens[4] = {1u, m_impl->spriteViewGen, 1u, 1u};
    step = RegisterFrameViewsInternal(*m_impl, coreTexs, coreViews, coreGens);

    const size_t instBytes = batcher.UploadInstances().Size() * sizeof(render::Instance2D);
    const size_t vertBytes = batcher.MergedVertices().Size() * sizeof(render::Vertex2D);
    const size_t idx16Bytes = batcher.MergedIndices16().Size() * sizeof(uint16_t);
    const size_t idx32Bytes = batcher.MergedIndices32().Size() * sizeof(uint32_t);

    struct SlotBufSpec {
        rhi::BufferHandle* buf;
        size_t* cap;
        bool* validInTracker;
        size_t bytes;
        rhi::BufferUsage usage;
        const char* label;
    };
    const SlotBufSpec slotSpecs[4] = {
        {&slot.instanceBuf, &slot.instanceCapBytes, &slot.instanceValidInTracker, instBytes, rhi::BufferUsage::Vertex,
         R2D_CSTR("Runtime2D.Instances")},
        {&slot.meshVertBuf, &slot.meshVertCapBytes, &slot.meshVertValidInTracker, vertBytes, rhi::BufferUsage::Vertex,
         R2D_CSTR("Runtime2D.MeshVerts")},
        {&slot.meshIdx16Buf, &slot.meshIdx16CapBytes, &slot.meshIdx16ValidInTracker, idx16Bytes,
         rhi::BufferUsage::Index, R2D_CSTR("Runtime2D.MeshIdx16")},
        {&slot.meshIdx32Buf, &slot.meshIdx32CapBytes, &slot.meshIdx32ValidInTracker, idx32Bytes,
         rhi::BufferUsage::Index, R2D_CSTR("Runtime2D.MeshIdx32")},
    };
    for (uint32_t i = 0u; i < 4u && step.IsOk(); ++i) {
        if (slotSpecs[i].bytes > 0u) {
            const rhi::BufferHandle prev = *slotSpecs[i].buf;
            step = EnsureSlotBuffer(*slotSpecs[i].buf, *slotSpecs[i].cap, slotSpecs[i].bytes, slotSpecs[i].usage,
                                    slotSpecs[i].label);
            if (*slotSpecs[i].buf != prev) {
                *slotSpecs[i].validInTracker = false;
            }
        }
    }

    RenderFrameStats stats{};
    stats.batchCount = static_cast<uint32_t>(batches.Size());
    stats.jobVisibleSprites = m_jobVisibleSprites;
    stats.jobCulledSprites = m_jobCulledSprites;
    stats.visibilityHash = m_visibilityHash;
    stats.culledSprites = graphics.CulledCount() + m_jobCulledSprites;
    stats.orderHash = batcher.LastOrderHash();

    const uint32_t curEpoch = m_device->GetEpoch();
    for (size_t bi = 0u; bi < batches.Size() && step.IsOk(); ++bi) {
        const render::DrawBatch2D& b = batches[bi];

        // C08-01: Record live per-frame WarmupPipelineIndex hits when pipeline index is active.
        if (m_impl->recordPipelineHit != nullptr) {
            m_impl->recordPipelineHit(*m_impl, *this, b.key.pipeline, curEpoch);
        }

        const rhi::SamplerHandle samp = b.key.sampler.IsValid() ? b.key.sampler : m_nearestSampler;
        const bool world = m_impl->worldCanvas != 0u && b.key.canvasId == m_impl->worldCanvas;
        const rhi::BindGroupHandle projection = world ? m_impl->worldBg[slotIdx] : slot.viewportBg;
        if (b.kind == render::Draw2DKind::InstancedQuad48B) {
            ++stats.instancedDraws;
            rhi::TextureViewHandle views[4] = {m_whiteView, m_whiteView, m_whiteView, m_whiteView};
            for (uint32_t s = 0u; s < b.textureSlotCount && s < 4u; ++s) {
                bool newlyCreated = false;
                Result<rhi::TextureViewHandle> tv = ResolveViewForFrame(b.textureSlots[s], &newlyCreated);
                if (tv.IsErr()) {
                    step = tv.GetError();
                    break;
                }
                if (newlyCreated && m_impl->externalViewCount > 0u) {
                    const Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[m_impl->externalViewCount - 1u];
                    step = m_impl->batchFrames.RegisterView(e.texture, e.view, e.generation);
                    if (step.IsErr()) {
                        break;
                    }
                }
                views[s] = tv.Value();
            }
            if (step.IsErr()) {
                break;
            }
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
            step = ResolveAndAddBatchBindGroupInternal(*m_impl, R2D_LABEL("Runtime2D.QuadBG"), m_quadTexBgl,
                                                       Span<const rhi::BindGroupEntry>(entries, 8u), projection);
        } else {
            ++stats.meshDraws;
            const rhi::TextureHandle srcTex = b.textureSlotCount > 0u ? b.textureSlots[0] : rhi::TextureHandle{};
            bool newlyCreated = false;
            Result<rhi::TextureViewHandle> tv = ResolveViewForFrame(srcTex, &newlyCreated);
            if (tv.IsErr()) {
                step = tv.GetError();
                break;
            }
            if (newlyCreated && m_impl->externalViewCount > 0u) {
                const Renderer2DImpl::ExternalViewEntry& e = m_impl->externalViews[m_impl->externalViewCount - 1u];
                step = m_impl->batchFrames.RegisterView(e.texture, e.view, e.generation);
                if (step.IsErr()) {
                    break;
                }
            }
            const rhi::BindGroupEntry entries[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(tv.Value())},
                {1u, rhi::BindGroupResource::FromSampler(samp)},
            };
            step = ResolveAndAddBatchBindGroupInternal(*m_impl, R2D_LABEL("Runtime2D.MeshBG"), m_meshTexBgl,
                                                       Span<const rhi::BindGroupEntry>(entries, 2u), projection);
        }
    }

    // Step 4: Prepare Batcher2D (allowStallReclaim=false, completeFinalSubmission=false, Load after PreWorld2D clear).
    CanvasFrameData vpUbo{};
    vpUbo.screen = {{2.0f / static_cast<float>(m_width), 0.0f, -1.0f, 0.0f},
                    {0.0f, -2.0f / static_cast<float>(m_height), 1.0f, 0.0f}};
    vpUbo.world = m_impl->worldProjection;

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

    // Step 5: Prepare TD-020 Path A / Path B (modal backdrop blur) / Path C (world vs full capture) state
    // and execute unified C09 7-slot RenderPipeline via ExecuteSegmentedFrame (deferStateCommit=true semantics).
    Renderer2DImpl::PostFrameState postFrame{};
    postFrame.enabledPassCount = batches.IsEmpty() ? 1u : 2u;
    render::SegmentedSubmitResult segResult{};
    uint64_t presentStartNs = encodeStartNs;
    uint64_t presentEndNs = encodeStartNs;
    if (step.IsOk()) {
        m_impl->passState.worldTargetTex = targetTex;
        m_impl->passState.worldTargetView = targetView;
        m_impl->passState.finalTargetTex = targetTex;
        m_impl->passState.finalTargetView = targetView;
        m_impl->passState.targetExtent = rhi::Extent2D{m_width, m_height};
        m_impl->passState.clearColor = clearColor;
        m_impl->passState.batcher = &batcher;
        m_impl->passState.worldBatchBegin = 0u;
        m_impl->passState.worldBatchEnd = batches.Size();
        m_impl->passState.uiBatchBegin = batches.Size();
        m_impl->passState.uiBatchEnd = batches.Size();
        m_impl->passState.splitWorldAndUi = false;
        m_impl->passState.modalBackdropBlurEnabled = false;
        m_impl->passState.blurActive = false;
        m_impl->passState.captureWorld = false;
        m_impl->passState.captureFullFrame = false;
        m_impl->passState.instanceBuf = slot.instanceBuf;
        m_impl->passState.meshVertBuf = slot.meshVertBuf;
        m_impl->passState.meshIdx16Buf = slot.meshIdx16Buf;
        m_impl->passState.meshIdx32Buf = slot.meshIdx32Buf;
        m_impl->passState.viewportUbo = slot.viewportUbo;
        m_impl->passState.instanceBytes = instBytes;
        m_impl->passState.meshVertBytes = vertBytes;
        m_impl->passState.meshIdx16Bytes = idx16Bytes;
        m_impl->passState.meshIdx32Bytes = idx32Bytes;
        m_impl->passState.hasInstances = instBytes > 0u;
        m_impl->passState.hasMeshVerts = vertBytes > 0u;
        m_impl->passState.hasMeshIdx16 = idx16Bytes > 0u;
        m_impl->passState.hasMeshIdx32 = idx32Bytes > 0u;
        m_impl->passState.whiteTex = m_whiteTex;
        m_impl->passState.faultMode = m_impl->faultMode;
        m_impl->passState.recordedResult = render::BatchSubmitResult{};

        if (m_impl->preparePostFrameFn != nullptr) {
            step = m_impl->preparePostFrameFn(*m_impl, *m_device, m_colorFormat, m_width, m_height, targetTex,
                                              targetView, m_whiteView, m_quadTexBgl, m_viewportBgl, m_nearestSampler,
                                              m_linearSampler, m_quadOpaquePipeline, m_quadAlphaPipeline,
                                              m_quadAdditivePipeline, batches, postFrame);
        }
    }

    if (step.IsOk()) {
        const uint32_t enabledPassCount = postFrame.enabledPassCount;
        const bool needPostPasses = postFrame.needPostPasses;
        const bool splitWorldAndUi = postFrame.splitWorldAndUi;

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        const bool splitTwoSegments =
            !splitWorldAndUi && !batches.IsEmpty() &&
            (m_impl->faultMode == RenderGraphFaultMode::ForceTwoSegmentSplit ||
             m_impl->faultMode == RenderGraphFaultMode::FailSecondSegmentPreSubmit);
        const uint32_t segCount = splitTwoSegments ? 2u : 1u;
#else
        const uint32_t segCount = 1u;
        (void)splitWorldAndUi;
#endif

        rhi::CommandEncoderDescriptor encDesc{};
        const size_t extraCmds = needPostPasses ? 160u : 32u;
        if (!batches.IsEmpty()) {
            const Result<rhi::CommandEncoderDescriptor> sized =
                batcher.ComputeCommandRegionSize(extraCmds, 0u, R2D_LABEL("Runtime2D.Segment"));
            if (sized.IsOk()) {
                encDesc = sized.Value();
            } else {
                step = sized.GetError();
            }
        } else if (needPostPasses) {
            encDesc.label = R2D_LABEL("Runtime2D.Segment");
            encDesc.commandLimit = static_cast<uint32_t>(extraCmds);
            encDesc.arenaCapacityBytes = extraCmds * rhi::kCommandRecordAlignment;
        }

        render::FrameSegmentSpec segSpecs[2]{};
        for (uint32_t s = 0u; s < segCount && step.IsOk(); ++s) {
            step = m_impl->segEncoders[s].Initialize(*m_device, m_allocator, encDesc);
        }
        if (step.IsOk()) {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            if (segCount == 1u) {
                segSpecs[0] = render::FrameSegmentSpec{0u, enabledPassCount, &m_impl->segEncoders[0],
                                                       &m_impl->segCmdBufs[0]};
            } else {
                segSpecs[0] = render::FrameSegmentSpec{0u, 1u, &m_impl->segEncoders[0], &m_impl->segCmdBufs[0]};
                segSpecs[1] = render::FrameSegmentSpec{1u, 1u, &m_impl->segEncoders[1], &m_impl->segCmdBufs[1]};
            }
            const uint32_t uploadSegIdx = (segCount == 2u) ? 1u : 0u;
#else
            segSpecs[0] = render::FrameSegmentSpec{0u, enabledPassCount, &m_impl->segEncoders[0],
                                                   &m_impl->segCmdBufs[0]};
            const uint32_t uploadSegIdx = 0u;
#endif

            // TD-014: Populate RenderPipeline plannedUploads once; autoFlushPlannedUploads=true flushes
            // each live upload once after whole-frame preflight (zero double-upload in preSubmitFn!).
            m_impl->plannedUploadsScratch.Clear();
            uint64_t plannedUploadTotalBytes = 0u;
            const size_t batchUploadCount = batches.IsEmpty() ? 0u : batcher.Uploads().Size();
            const size_t reserveCount = batchUploadCount + (needPostPasses ? 2u : 0u);
            if (reserveCount > 0u) {
                if (!m_impl->plannedUploadsScratch.Reserve(reserveCount)) {
                    step = Result<void>::Failure(
                        MakeRendererError(ErrorCode::OutOfMemory, "planned upload scratch allocation failed", 63u));
                }
            }
            if (step.IsOk() && needPostPasses && m_impl->queuePostUploadsFn != nullptr) {
                step = m_impl->queuePostUploadsFn(*m_impl, *m_device, plannedUploadTotalBytes);
            }
            if (step.IsOk() && !batches.IsEmpty()) {
                const Span<const render::BatchUpload2D> uploads = batcher.Uploads();
                for (size_t i = 0u; i < uploads.Size() && step.IsOk(); ++i) {
                    const render::BatchUpload2D& u = uploads[i];
                    render::PlannedBufferUpload pu{};
                    pu.buffer = u.buffer;
                    pu.offset = u.offset;
                    pu.bytes = u.bytes;
                    pu.segmentIndex = uploadSegIdx;
                    pu.beforePassIndex = 1u;
                    pu.exclusiveToPass = false;
                    pu.dynamicSize = (u.buffer == slot.instanceBuf || u.buffer == slot.meshVertBuf ||
                                      u.buffer == slot.meshIdx16Buf || u.buffer == slot.meshIdx32Buf);
                    (void)m_impl->plannedUploadsScratch.TryPushBack(pu);
                    plannedUploadTotalBytes += static_cast<uint64_t>(u.bytes.Size());
                }
            }

            if (step.IsOk()) {
                struct PreSubmitCtx {
                    Renderer2DImpl* impl = nullptr;
                    uint32_t uploadSegmentIndex = 0u;
                    bool hasBatches = false;
                    uint64_t* presentStartNs = nullptr;
                } preCtx{m_impl, uploadSegIdx, !batches.IsEmpty(), &presentStartNs};

                auto preSubmitFn = [](rhi::u32 segIdx, void* raw) noexcept -> Result<void> {
                    auto* pc = static_cast<PreSubmitCtx*>(raw);
                    if (segIdx == 0u && pc->presentStartNs != nullptr) {
                        *pc->presentStartNs = pc->impl->SampleClockNs();
                    }
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
                    if (segIdx == 1u && pc->impl->faultMode == RenderGraphFaultMode::FailSecondSegmentPreSubmit) {
                        return Result<void>::Failure(MakeRendererError(
                            ErrorCode::InternalError, "injected second segment pre-submit failure", 61u));
                    }
                    if (pc->hasBatches && segIdx == pc->uploadSegmentIndex &&
                        pc->impl->faultMode == RenderGraphFaultMode::FailMidUpload) {
                        return Result<void>::Failure(
                            MakeRendererError(ErrorCode::IOError, "injected mid-upload failure", 62u));
                    }
#endif
                    return Result<void>::Success();
                };

                // TD-015: Sync ONLY genuinely committed written ranges from the RHI device into tracker.
                // Never forge fullCoverage=true; this frame's dynamic uploads enter candidate state via plannedUploads.
                for (uint32_t i = 0u; i < 4u; ++i) {
                    SeedTextureInTracker(*m_impl, *m_device, coreTexs[i]);
                }
                if (m_impl->seedProjectTexturesFn != nullptr) {
                    m_impl->seedProjectTexturesFn(*m_impl, *m_device);
                }
                for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
                    SeedTextureInTracker(*m_impl, *m_device, m_impl->externalViews[i].texture);
                }
                if (!batches.IsEmpty()) {
                    SeedBufferInTracker(*m_impl, *m_device, slot.viewportUbo);
                }
                for (uint32_t i = 0u; i < 4u; ++i) {
                    if (slotSpecs[i].bytes > 0u) {
                        SeedBufferInTracker(*m_impl, *m_device, *slotSpecs[i].buf);
                    }
                }
                for (size_t bi = 0u; bi < batches.Size(); ++bi) {
                    const render::DrawBatch2D& b = batches[bi];
                    if (b.usesExternalGpuBuffers) {
                        SeedBufferInTracker(*m_impl, *m_device, b.externalVertexBuffer);
                        SeedBufferInTracker(*m_impl, *m_device, b.externalIndexBuffer);
                    }
                    for (uint32_t s = 0u; s < b.textureSlotCount && s < 4u; ++s) {
                        SeedTextureInTracker(*m_impl, *m_device, b.textureSlots[s]);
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
                rctx.plannedUploads = m_impl->plannedUploadsScratch.AsSpan();
                rctx.autoFlushPlannedUploads = true;
                rctx.enableDeadPassCulling = true;
                rctx.enablePassMerging = m_impl->post.passMergingEnabled;
                rctx.hasReadback = postFrame.captureWorld || postFrame.captureFullFrame;
                rctx.hasPostProcess = postFrame.blurActive;
                rctx.preflightHandle = m_device->GetPreflightHandle();

                struct SubmitPrefix {
                    Renderer2DImpl& impl;
                    Result<void> (*callback)(void*) noexcept;
                    void* context;
                } prefix{*m_impl, beforeUpload, prepareCtx};
                if (beforeUpload != nullptr) {
                    rctx.prefixSegments = {m_impl->prefixSegments.Data(), m_impl->prefixCount};
                    rctx.prefixColors = {m_impl->prefixColors.Data(), m_impl->prefixCount};
                    rctx.prefixUploads = m_impl->prefixUploads.AsSpan();
                    rctx.prefixContext = &prefix;
                    rctx.submitPrefix = [](void* data) noexcept -> Result<void> {
                        auto& p = *static_cast<SubmitPrefix*>(data);
                        p.impl.submittingPrefix = true;
                        const auto result = p.callback(p.context);
                        p.impl.submittingPrefix = false;
                        if (result.IsOk() && p.impl.submittedPrefix != p.impl.prefixCount) {
                            return MakeRendererError(ErrorCode::InvalidState, "incomplete offscreen prefix", 88u);
                        }
                        return result;
                    };
                }
                step = m_impl->renderPipeline.ExecuteSegmentedFrame(
                    rctx, Span<const render::FrameSegmentSpec>(segSpecs, segCount), preSubmitFn, &preCtx, segResult);
                presentEndNs = m_impl->SampleClockNs();
                // If a later prefix target failed, earlier writes remain real on the device.
                // Reconcile those writes only after the speculative tracker has rolled back.
                if (!step && m_impl->submittedPrefix < m_impl->prefixCount) {
                    for (uint32_t i = 0; i < m_impl->submittedPrefix; ++i) {
                        SeedTextureInTracker(*m_impl, *m_device, m_impl->prefixColors[i],
                                             rhi::ResourceLayout::ColorAttachment, true);
                    }
                }
                DiscardPreparedOffscreenTargets();

                if (step.IsOk()) {
                    // A clear-only submission did not upload this slot's camera constants.
                    if (!batches.IsEmpty()) {
                        slot.uboDirty = false;
                        slot.uboValidInTracker = true;
                    }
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
                    stats.uploadBytes = segResult.succeededPlannedUploads > 0u ? plannedUploadTotalBytes : 0u;
                    stats.submissionToken = segResult.lastValidPrefixToken;
                } else {
                    // P1-03 / TD-014 / TD-015: Partial upload or frame failure MUST NEVER leave unuploaded/failed
                    // buffers marked validly initialized in ResourceStateTracker!
                    rhi::ResourceStateTracker& tracker = m_impl->renderPipeline.StateTracker();
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
                    if (m_impl->faultMode == RenderGraphFaultMode::FailMidUpload) {
                        const Span<const render::BatchUpload2D> uploads = batcher.Uploads();
                        for (size_t i = 0u; i < uploads.Size(); ++i) {
                            tracker.InvalidateResourceContents(rhi::ResourceKind::Buffer, uploads[i].buffer.value, 0u,
                                                               0u);
                        }
                        slot.uboDirty = true;
                        slot.uboValidInTracker = false;
                        slot.instanceValidInTracker = false;
                        slot.meshVertValidInTracker = false;
                        slot.meshIdx16ValidInTracker = false;
                        slot.meshIdx32ValidInTracker = false;
                    }
#else
                    (void)tracker;
#endif
                    stats.chunksSubmitted = segResult.succeededSegments;
                    stats.submissionToken = segResult.lastValidPrefixToken;
                }
            } else {
                for (uint32_t s = 0u; s < segCount; ++s) {
                    m_impl->segEncoders[s].Abort();
                }
                presentEndNs = m_impl->SampleClockNs();
            }
        }
    } else {
        presentEndNs = m_impl->SampleClockNs();
    }

    // Step 6: End BatchFrames2D with last valid prefix token (or empty token if zero segments were submitted).
    const rhi::SubmissionToken retireToken = segResult.lastValidPrefixToken;
    m_impl->currentMainToken = retireToken;
    (void)m_impl->batchFrames.EndFrame(retireToken);
    ReclaimRetiredExternalViews();
    if (retireToken.IsValid()) {
        slot.inFlightToken = retireToken;
        m_impl->lastSubmittedFrameToken = retireToken;
        // Pin lastUsedToken on external views touched in this frame so explicit invalidation / LRU eviction
        // retires views safely behind the GPU fence instead of destroying them every frame (G13 / RFC-0012)!
        for (uint32_t i = 0u; i < m_impl->externalViewCount; ++i) {
            if (m_impl->externalViews[i].lastUsedFrame >= m_impl->graphFrameIndex) {
                m_impl->externalViews[i].lastUsedToken = retireToken;
            }
        }
    }
    m_lastFrameDirectTarget = (!m_createOffscreenTarget) || (overrideColorView.IsValid() && overrideColorView != m_colorView);

    // Step 7: Record C09 + C10 + TD-020 Path A/B/C telemetry and encode/present cost breakdown.
    if (step.IsOk()) {
        m_impl->lastBatchBreakStats = batcher.BreakStats();
    }
    RecordFrameTelemetryInternal(*m_impl, segResult, step, retireToken, slotIdx, m_deviceGeneration, encodeStartNs,
                                 presentStartNs, presentEndNs);
    {
        const render::FramePlanStats& ps = m_impl->renderPipeline.LastPlanStats();
        FramePathTelemetry& fpt = m_impl->lastPathTelemetry;
        fpt.logicalPassCount = ps.enabledPassCount;
        fpt.physicalPassCount = ps.physicalPassCount;
        fpt.mergedPassCount = ps.mergedPassCount;
        fpt.culledPassCount = ps.culledPassCount;
        fpt.blurPassesExecuted = 0u;
        fpt.blurPassesCulled = 0u;
        fpt.modalBackdropBlurEnabled = false;
        fpt.modalBackdropBlurActive = false;
        fpt.worldCaptureExecuted = false;
        fpt.fullFrameCaptureExecuted = false;
        fpt.passMergingEnabled = m_impl->post.passMergingEnabled;
        if (m_impl->finishPostFrameFn != nullptr) {
            m_impl->finishPostFrameFn(*m_impl, m_width, m_height, m_deviceGeneration, step.IsOk(), postFrame);
        }
    }

    stats.waitIdleCalls = m_waitIdleCalls;
    stats.readbackCount = m_readbackCount;
    if (outStats != nullptr) {
        *outStats = stats;
    }
    return step;
}

Result<void> Renderer2D::ReadbackTextureRGBA8(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                              Span<uint8_t> outRgba) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 10u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before readback", 10u));
    }
    if (!texture.IsValid() || width == 0u || height == 0u) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::InvalidArgument, "invalid texture or dimensions for readback", 10u));
    }
    const size_t requiredBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (outRgba.Data() == nullptr || outRgba.Size() < requiredBytes) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::OutOfCapacity, "readback buffer too small", 11u));
    }

    // Explicit on-demand synchronization ONLY on requested readback.
    const Result<void> waited = m_device->WaitIdle();
    ++m_waitIdleCalls;
    if (waited.IsErr()) {
        return waited;
    }

    if (m_readbackProvider != nullptr) {
        const Result<void> rb =
            m_readbackProvider->ReadTextureRGBA8(texture, width, height, outRgba.Subspan(0u, requiredBytes));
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
    return Result<void>::Success();
}

Result<void> Renderer2D::ReadbackRGBA8(Span<uint8_t> outRgba) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 10u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before ReadbackRGBA8",
                              10u));
    }
    if (!m_colorTex.IsValid()) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "offscreen target unavailable", 10u));
    }
    Result<void> r = ReadbackTextureRGBA8(m_colorTex, m_width, m_height, outRgba);
    if (r.IsOk()) {
        m_readbackPending = false;
    }
    return r;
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

void Renderer2D::SetScreenCanvasId(uint16_t screenCanvasId) noexcept {
    if (m_impl != nullptr) {
        m_impl->screenCanvasId = screenCanvasId;
    }
}

void Renderer2D::RecordOffscreenFrameStats(uint32_t targetsRendered, uint32_t passCount, uint32_t submitCount,
                                           uint64_t cpuRenderNs) noexcept {
    if (m_impl != nullptr) {
        m_impl->lastPathTelemetry.offscreenTargetsRendered = targetsRendered;
        m_impl->lastPathTelemetry.offscreenPassCount = passCount;
        m_impl->lastPathTelemetry.offscreenSubmitCount = submitCount;
        m_impl->lastPathTelemetry.offscreenCpuRenderNs = cpuRenderNs;
    }
}

void Renderer2D::SetRuntimeAppLifecycleHooks(
    void* ctx, Result<void> (*onRebound)(void* ctx, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept,
    void (*onLost)(void* ctx) noexcept, void (*onShutdown)(void* ctx) noexcept) noexcept {
    if (m_impl != nullptr) {
        m_impl->runtimeHookCtx = ctx;
        m_impl->runtimeOnRebound = onRebound;
        m_impl->runtimeOnLost = onLost;
        m_impl->runtimeOnShutdown = onShutdown;
    }
}

void Renderer2D::SetModalBackdropBlurEnabled(bool enabled) noexcept {
    if (m_impl == nullptr || m_impl->post.modalBackdropBlurEnabled == enabled) {
        return;
    }
    if (enabled) {
        InstallPostHooksInternal(*m_impl);
    }
    m_impl->post.modalBackdropBlurEnabled = enabled;
    if (!enabled) {
        // Release blur-only GPU textures when modal backdrop blur is explicitly disabled.
        Renderer2DImpl::PostResources& p = m_impl->post;
        const bool live = m_device != nullptr && !m_deviceLost && !m_device->IsLost();
        if (live) {
            (void)m_device->WaitIdle();
        }
        if (m_impl->renderPipeline.IsInitialized()) {
            const rhi::TextureHandle txs[3] = {p.blurSceneTex, p.blurTexX, p.blurTexY};
            for (uint32_t i = 0u; i < 3u; ++i) {
                if (txs[i].IsValid()) {
                    (void)m_impl->renderPipeline.StateTracker().UnregisterTexture(txs[i].value);
                }
            }
        }
        rhi::BindGroupHandle* bgs[5] = {&p.blurHSceneBg, &p.blurVBg, &p.compSceneBg, &p.compBlurBg, &p.worldCapSceneBg};
        for (auto* bg : bgs) {
            if (live && bg->IsValid()) {
                (void)m_device->DestroyBindGroup(*bg);
            }
            *bg = {};
        }
        rhi::TextureViewHandle* vs[3] = {&p.blurViewY, &p.blurViewX, &p.blurSceneView};
        rhi::TextureHandle* ts[3] = {&p.blurTexY, &p.blurTexX, &p.blurSceneTex};
        for (uint32_t i = 0u; i < 3u; ++i) {
            if (live) {
                if (vs[i]->IsValid()) {
                    (void)m_device->DestroyTextureView(*vs[i]);
                }
                if (ts[i]->IsValid()) {
                    (void)m_device->DestroyTexture(*ts[i]);
                }
            }
            *vs[i] = {};
            *ts[i] = {};
        }
        p.blurResidentBytes = 0u;
    }
    if (m_impl->renderPipeline.IsInitialized()) {
        m_impl->renderPipeline.InvalidatePlanCache();
    }
    ++m_impl->graphResourceVersion;
}

bool Renderer2D::IsModalBackdropBlurEnabled() const noexcept {
    return m_impl != nullptr && m_impl->post.modalBackdropBlurEnabled;
}

void Renderer2D::SetModalBackdropActive(bool active) noexcept {
    if (m_impl != nullptr && m_impl->post.modalBackdropActive != active) {
        m_impl->post.modalBackdropActive = active;
        if (m_impl->renderPipeline.IsInitialized()) {
            m_impl->renderPipeline.InvalidatePlanCache();
        }
        ++m_impl->graphResourceVersion;
    }
}

bool Renderer2D::IsModalBackdropActive() const noexcept {
    return m_impl != nullptr && m_impl->post.modalBackdropActive;
}

void Renderer2D::SetPassMergingEnabled(bool enabled) noexcept {
    if (m_impl != nullptr && m_impl->post.passMergingEnabled != enabled) {
        m_impl->post.passMergingEnabled = enabled;
        if (m_impl->renderPipeline.IsInitialized()) {
            m_impl->renderPipeline.InvalidatePlanCache();
        }
    }
}

bool Renderer2D::IsPassMergingEnabled() const noexcept {
    return m_impl == nullptr || m_impl->post.passMergingEnabled;
}

void Renderer2D::RequestWorldCapture() noexcept {
    if (m_impl != nullptr) {
        InstallPostHooksInternal(*m_impl);
        m_impl->post.pendingWorldCapture = true;
        m_impl->post.capturedWorldStaleByResize = false;
    }
}

void Renderer2D::RequestFullFrameCapture() noexcept {
    if (m_impl != nullptr) {
        InstallPostHooksInternal(*m_impl);
        m_impl->post.pendingFullFrameCapture = true;
        m_impl->post.capturedFullStaleByResize = false;
    }
}

void Renderer2D::CancelPendingCaptures() noexcept {
    if (m_impl != nullptr) {
        m_impl->post.pendingWorldCapture = false;
        m_impl->post.pendingFullFrameCapture = false;
    }
}

bool Renderer2D::HasPendingWorldCapture() const noexcept {
    return m_impl != nullptr && m_impl->post.pendingWorldCapture;
}

bool Renderer2D::HasPendingFullFrameCapture() const noexcept {
    return m_impl != nullptr && m_impl->post.pendingFullFrameCapture;
}

bool Renderer2D::HasCapturedWorldFrame() const noexcept {
    return m_impl != nullptr && m_impl->post.capturedWorldValid && m_impl->post.worldCaptureTex.IsValid() &&
           m_impl->post.capturedWorldGen == m_deviceGeneration;
}

bool Renderer2D::HasCapturedFullFrame() const noexcept {
    return m_impl != nullptr && m_impl->post.capturedFullValid && m_impl->post.fullCaptureTex.IsValid() &&
           m_impl->post.capturedFullGen == m_deviceGeneration;
}

Result<void> Renderer2D::ReadbackWorldCaptureRGBA8(Span<uint8_t> outRgba) noexcept {
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 72u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before capture readback",
                              72u));
    }
    if (m_impl->post.capturedWorldStaleByResize) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::StaleLease, "world capture invalidated by surface resize", 72u));
    }
    if (!HasCapturedWorldFrame()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::InvalidState, "no valid world capture available", 72u));
    }
    return ReadbackTextureRGBA8(m_impl->post.worldCaptureTex, m_impl->post.capturedWorldWidth,
                                m_impl->post.capturedWorldHeight, outRgba);
}

Result<void> Renderer2D::ReadbackFullFrameCaptureRGBA8(Span<uint8_t> outRgba) noexcept {
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 73u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; call RebindDevice before capture readback",
                              73u));
    }
    if (m_impl->post.capturedFullStaleByResize) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::StaleLease, "full-frame capture invalidated by surface resize", 73u));
    }
    if (!HasCapturedFullFrame()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::InvalidState, "no valid full-frame capture available", 73u));
    }
    return ReadbackTextureRGBA8(m_impl->post.fullCaptureTex, m_impl->post.capturedFullWidth,
                                m_impl->post.capturedFullHeight, outRgba);
}

FramePathTelemetry Renderer2D::LastFramePathTelemetry() const noexcept {
    return m_impl != nullptr ? m_impl->lastPathTelemetry : FramePathTelemetry{};
}

Result<void> Renderer2D::SetWorldYSortRange(float minY, float maxY, bool invertY) noexcept {
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 74u));
    }
    const render::YSortRange2D candidate{minY, maxY, render::kDefaultYSortQuantizationBits, invertY};
    Result<void> valid = render::ValidateYSortRange2D(candidate);
    if (valid.IsErr()) {
        return valid;
    }
    m_impl->worldYSortRange = candidate;
    m_impl->worldYSortEnabled = true;
    return Result<void>::Success();
}

void Renderer2D::ClearWorldYSortRange() noexcept {
    if (m_impl != nullptr) {
        m_impl->worldYSortEnabled = false;
        m_impl->worldYSortRange = render::YSortRange2D{};
    }
}

bool Renderer2D::IsWorldYSortEnabled() const noexcept {
    return m_impl != nullptr && m_impl->worldYSortEnabled;
}

render::YSortRange2D Renderer2D::WorldYSortRange() const noexcept {
    return m_impl != nullptr ? m_impl->worldYSortRange : render::YSortRange2D{};
}

render::BatchBreakStats Renderer2D::QueryLastBatchBreakStats() const noexcept {
    return m_impl != nullptr ? m_impl->lastBatchBreakStats : render::BatchBreakStats{};
}

Result<void> Renderer2D::PrepareOffscreenTarget(
    rhi::TextureHandle targetTex, uint32_t targetWidth, uint32_t targetHeight, const Mat3& worldToTargetPixel,
    rhi::Rect2D clampedViewport, rhi::ColorF clearColor, const render::Graphics2D& graphics, render::Batcher2D& batcher,
    uint32_t* outDrawCalls, bool skipDrawsOnEmptyViewport) noexcept {
    if (outDrawCalls != nullptr) {
        *outDrawCalls = 0u;
    }
    if (!m_initialized || m_impl == nullptr) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::InvalidState, "Renderer2D not initialized", 80u));
    }
    if (m_deviceLost || m_device == nullptr || m_device->IsLost()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::DeviceLost, "renderer device lost; cannot render offscreen target", 80u));
    }
    if (m_impl->textureBatch) {
        return MakeRendererError(ErrorCode::InvalidState, "offscreen draw during project texture batch", 80u);
    }
    if (!targetTex.IsValid() || targetWidth == 0u || targetHeight == 0u) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::InvalidArgument, "invalid offscreen render target handle or dimensions", 81u));
    }
    if (m_impl->prefixCount >= kMaxOffscreenGpuTargets || m_impl->submittingPrefix) {
        return MakeRendererError(ErrorCode::OutOfCapacity, "offscreen prefix is full or busy", 89u);
    }
    if (m_impl->prefixCount == 0u) {
        m_impl->pinnedFromSeq = m_impl->offscreenSeq + 1u;
    }
    m_impl->destroyOffscreenGpuResourcesFn = &DestroyOffscreenGpuResourcesInternal;
    if (m_device->GetTextureDesc(targetTex).IsErr()) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::InvalidHandle, "offscreen render target texture not live on active device",
                              82u));
    }

    // Zero WaitIdle: poll only to retire completed ring slots.
    m_device->Poll();
    RetryOffscreenGroups(*m_impl, *m_device);
    ReclaimRetiredExternalViews();
    const uint32_t curEpoch = m_device->GetEpoch();

    // Find or allocate a per-target GPU slot (sweep stale handles whose texture was destroyed).
    uint32_t targetSlotIdx = kMaxOffscreenGpuTargets;
    uint32_t freeSlotIdx = kMaxOffscreenGpuTargets;
    uint32_t lruSlotIdx = kMaxOffscreenGpuTargets;
    uint64_t lruSeq = UINT64_MAX;
    for (uint32_t i = 0u; i < kMaxOffscreenGpuTargets; ++i) {
        Renderer2DImpl::OffscreenTargetGpuSlot& s = m_impl->offscreenSlots[i];
        if (!s.occupied) {
            if (freeSlotIdx == kMaxOffscreenGpuTargets) {
                freeSlotIdx = i;
            }
            continue;
        }
        if (s.deviceGeneration != m_deviceGeneration || m_device->GetTextureDesc(s.texture).IsErr()) {
            if (!ReleaseAttachmentView(s, m_device)) continue;
            if (freeSlotIdx == kMaxOffscreenGpuTargets) {
                freeSlotIdx = i;
            }
            continue;
        }
        if (s.retiring) {
            if (s.texture == targetTex) {
                return MakeRendererError(ErrorCode::OutOfCapacity, "attachment retirement pending", 96u);
            }
            continue;
        }
        if (s.texture == targetTex) {
            if (s.prepared) {
                return MakeRendererError(ErrorCode::AlreadyExists, "duplicate offscreen target", 90u);
            }
            targetSlotIdx = i;
            break;
        }
        if (!s.prepared && s.lastUsedSeq < lruSeq) {
            lruSeq = s.lastUsedSeq;
            lruSlotIdx = i;
        }
    }
    if (targetSlotIdx >= kMaxOffscreenGpuTargets) {
        targetSlotIdx = (freeSlotIdx < kMaxOffscreenGpuTargets) ? freeSlotIdx : lruSlotIdx;
        if (targetSlotIdx >= kMaxOffscreenGpuTargets) {
            return Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfCapacity, "offscreen GPU target slot table full", 83u));
        }
        Renderer2DImpl::OffscreenTargetGpuSlot& s = m_impl->offscreenSlots[targetSlotIdx];
        if (s.occupied) {
            const auto released = ReleaseAttachmentView(s, m_device);
            if (!released) return released;
        }
        rhi::TextureViewDesc tvd{};
        tvd.label = R2D_LABEL("Runtime2D.OffscreenRTView");
        auto created = m_device->CreateTextureView(targetTex, tvd);
        if (!created) {
            return created.GetError();
        }
        s.view = created.Value();
        s.occupied = true;
        s.texture = targetTex;
        s.deviceGeneration = m_deviceGeneration;
    }

    Renderer2DImpl::OffscreenTargetGpuSlot& gpuSlot = m_impl->offscreenSlots[targetSlotIdx];
    gpuSlot.lastUsedSeq = ++m_impl->offscreenSeq;

    // Acquire a genuinely free ring slot for this offscreen target (0 WaitIdle).
    uint32_t ringIdx = kFrameSlots;
    for (uint32_t r = 0u; r < kFrameSlots; ++r) {
        const rhi::SubmissionToken tok = gpuSlot.ring[r].inFlightToken;
        if (!tok.IsValid() || tok.epoch != curEpoch || m_device->IsComplete(tok)) {
            ringIdx = r;
            break;
        }
    }
    if (ringIdx >= kFrameSlots) {
        return Result<void>::Failure(
            MakeRendererError(ErrorCode::OutOfCapacity, "all offscreen target ring slots in flight", 84u));
    }
    Renderer2DImpl::OffscreenRingBuffers& rb = gpuSlot.ring[ringIdx];

    gpuSlot.uploads.Clear();
    if (!gpuSlot.uploads.GetAllocator().IsValid()) {
        gpuSlot.uploads = Array<render::BatchUpload2D>(m_allocator);
        gpuSlot.uploadStorage = Array<uint8_t>(m_allocator);
    }
    const bool drawContent = !skipDrawsOnEmptyViewport && clampedViewport.width > 0u && clampedViewport.height > 0u &&
                             !graphics.Items().IsEmpty();

    Result<void> step = Result<void>::Success();
    Span<const render::DrawBatch2D> batches{};
    if (drawContent) {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = m_maxTextureSlots;
        bcfg.uploadChunkBytes = 2u * 1024u * 1024u;
        step = CompileBatcherForFrameInternal(*m_impl, graphics, batcher, bcfg);
        if (step.IsOk()) {
            batches = batcher.Batches();
        }
    }

    if (step.IsOk() && drawContent && !batches.IsEmpty()) {
        if (!rb.viewportUbo.IsValid()) {
            rhi::BufferDesc uboDesc{};
            uboDesc.label = R2D_LABEL("Runtime2D.OffscreenVpUBO");
            uboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            uboDesc.memory = rhi::MemoryType::CPUToGPU;
            uboDesc.size = sizeof(ViewportUboData);
            step = TakeHandle(m_device->CreateBuffer(uboDesc), rb.viewportUbo);
        }
        // A failed bind group allocation leaves a reusable UBO, not a complete pair.
        if (step.IsOk() && !rb.viewportBg.IsValid()) {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
            if (m_impl->failNextOffscreenBinding) {
                m_impl->failNextOffscreenBinding = false;
                return MakeRendererError(ErrorCode::OutOfMemory, "injected viewport binding failure", 91u);
            }
#endif
            const rhi::BindGroupEntry e{
                0u, rhi::BindGroupResource::FromBuffer(rb.viewportUbo, 0u, sizeof(ViewportUboData))};
            step = TakeHandle(
                m_device->CreateBindGroup(
                    {R2D_LABEL("Runtime2D.OffscreenVpBG"), m_viewportBgl, Span<const rhi::BindGroupEntry>(&e, 1u)}),
                rb.viewportBg);
        }
        const size_t instBytes = batcher.UploadInstances().Size() * sizeof(render::Instance2D);
        const size_t vertBytes = batcher.MergedVertices().Size() * sizeof(render::Vertex2D);
        const size_t idx16Bytes = batcher.MergedIndices16().Size() * sizeof(uint16_t);
        const size_t idx32Bytes = batcher.MergedIndices32().Size() * sizeof(uint32_t);
        if (step.IsOk() && instBytes > 0u) {
            step = EnsureSlotBuffer(rb.instanceBuf, rb.instanceCapBytes, instBytes, rhi::BufferUsage::Vertex,
                                    R2D_CSTR("Runtime2D.OffscreenInst"));
        }
        if (step.IsOk() && vertBytes > 0u) {
            step = EnsureSlotBuffer(rb.meshVertBuf, rb.meshVertCapBytes, vertBytes, rhi::BufferUsage::Vertex,
                                    R2D_CSTR("Runtime2D.OffscreenVert"));
        }
        if (step.IsOk() && idx16Bytes > 0u) {
            step = EnsureSlotBuffer(rb.meshIdx16Buf, rb.meshIdx16CapBytes, idx16Bytes, rhi::BufferUsage::Index,
                                    R2D_CSTR("Runtime2D.OffscreenIdx16"));
        }
        if (step.IsOk() && idx32Bytes > 0u) {
            step = EnsureSlotBuffer(rb.meshIdx32Buf, rb.meshIdx32CapBytes, idx32Bytes, rhi::BufferUsage::Index,
                                    R2D_CSTR("Runtime2D.OffscreenIdx32"));
        }

        // Resolve bind groups for each compiled batch.
        m_impl->offscreenBgPairsScratch.Clear();
        m_impl->offscreenBindingsScratch.Clear();
        if (step.IsOk() &&
            (!m_impl->offscreenBgPairsScratch.Reserve(batches.Size() * 2u) ||
             !m_impl->offscreenBindingsScratch.Reserve(batches.Size()))) {
            step = Result<void>::Failure(
                MakeRendererError(ErrorCode::OutOfMemory, "offscreen batch bindings reserve failed", 85u));
        }
        for (size_t bi = 0u; bi < batches.Size() && step.IsOk(); ++bi) {
            const render::DrawBatch2D& b = batches[bi];
            const rhi::SamplerHandle samp = b.key.sampler.IsValid() ? b.key.sampler : m_nearestSampler;
            rhi::TextureViewHandle views[4] = {m_whiteView, m_whiteView, m_whiteView, m_whiteView};
            const bool isMesh = (b.kind != render::Draw2DKind::InstancedQuad48B);
            const uint32_t slotCount = isMesh ? 1u : (b.textureSlotCount < 4u ? b.textureSlotCount : 4u);
            for (uint32_t s = 0u; s < slotCount; ++s) {
                const rhi::TextureHandle srcTex = (s < b.textureSlotCount) ? b.textureSlots[s] : rhi::TextureHandle{};
                Result<rhi::TextureViewHandle> tv = ResolveViewForFrame(srcTex);
                if (tv.IsErr()) {
                    step = tv.GetError();
                    break;
                }
                views[s] = tv.Value();
            }
            if (step.IsErr()) {
                break;
            }
            Result<rhi::BindGroupHandle> bgRes = ResolveOffscreenBindGroupInternal(
                *m_impl, *m_device, isMesh, isMesh ? m_meshTexBgl : m_quadTexBgl, views, samp);
            if (bgRes.IsErr()) {
                step = bgRes.GetError();
                break;
            }
            (void)m_impl->offscreenBgPairsScratch.TryPushBack(bgRes.Value());
            (void)m_impl->offscreenBgPairsScratch.TryPushBack(rb.viewportBg);
        }

        const float sx = 2.0f / static_cast<float>(targetWidth);
        const float sy = -2.0f / static_cast<float>(targetHeight);
        const ViewportUboData vpUbo{
            {sx * worldToTargetPixel.m[0][0], sx * worldToTargetPixel.m[0][1], sx * worldToTargetPixel.m[0][2] - 1.0f,
             0.0f},
            {sy * worldToTargetPixel.m[1][0], sy * worldToTargetPixel.m[1][1], sy * worldToTargetPixel.m[1][2] + 1.0f,
             0.0f}};

        if (step.IsOk()) {
            for (size_t bi = 0u; bi < batches.Size(); ++bi) {
                render::BatchBindings2D bb{};
                bb.groups = Span<const rhi::BindGroupHandle>(m_impl->offscreenBgPairsScratch.Data() + bi * 2u, 2u);
                bb.textureGroup = 0u;
                (void)m_impl->offscreenBindingsScratch.TryPushBack(bb);
            }
            render::BatchSubmitConfig scfg{};
            scfg.device = m_device;
            scfg.colorTarget = gpuSlot.view;
            scfg.targetExtent = rhi::Extent2D{targetWidth, targetHeight};
            scfg.instanceGpuBuffer = rb.instanceBuf;
            scfg.meshVertexGpuBuffer = rb.meshVertBuf;
            scfg.meshIndex16GpuBuffer = rb.meshIdx16Buf;
            scfg.meshIndex32GpuBuffer = rb.meshIdx32Buf;
            scfg.initialColorLoadOp = rhi::LoadOp::Load;
            scfg.clearColor = clearColor;
            scfg.uploadChunkBytes = 2u * 1024u * 1024u;
            scfg.allowStallReclaim = false;
            scfg.completeFinalSubmission = false;
            scfg.bindings = m_impl->offscreenBindingsScratch.AsSpan();
            scfg.constants = render::BatchUpload2D{
                rb.viewportUbo, 0u, Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(&vpUbo), sizeof(vpUbo)), 0u};
            step = batcher.Prepare(graphics, scfg);
        }
        if (step.IsOk()) {
            // The batcher and vpUbo are reused by the next camera. Snapshot their
            // bytes now so later compilation cannot change this segment's uploads.
            const auto uploads = batcher.Uploads();
            size_t bytes = 0u;
            for (const auto& upload : uploads) {
                if (upload.bytes.Size() > UINT32_MAX - bytes) {
                    return MakeRendererError(ErrorCode::OutOfCapacity, "offscreen upload size overflow", 92u);
                }
                bytes += upload.bytes.Size();
            }
            if (!gpuSlot.uploads.Reserve(uploads.Size()) || !gpuSlot.uploadStorage.Reserve(bytes) ||
                uploads.Size() > UINT32_MAX - m_impl->prefixUploads.Size() ||
                !m_impl->prefixUploads.Reserve(m_impl->prefixUploads.Size() + uploads.Size())) {
                return MakeRendererError(ErrorCode::OutOfMemory, "offscreen upload storage exhausted", 93u);
            }
            uint8_t* dst = gpuSlot.uploadStorage.Data();
            for (auto upload : uploads) {
                if (upload.bytes.IsEmpty()) {
                    continue;
                }
                const size_t size = upload.bytes.Size();
                memcpy(dst, upload.bytes.Data(), size);
                upload.bytes = {dst, size};
                (void)gpuSlot.uploads.TryPushBack(upload);
                dst += size;
            }
        }
    }

    if (step.IsErr()) {
        return step.GetError();
    }

    rhi::CommandEncoderDescriptor encDesc{};
    if (drawContent && !batches.IsEmpty()) {
        Result<rhi::CommandEncoderDescriptor> sized =
            batcher.ComputeCommandRegionSize(32u, 0u, R2D_LABEL("Runtime2D.OffscreenRT"));
        if (sized.IsErr()) {
            return sized.GetError();
        }
        encDesc = sized.Value();
    } else {
        encDesc.label = R2D_LABEL("Runtime2D.OffscreenRTClear");
    }

    auto& enc = m_impl->offscreenEncoder;
    step = enc.Initialize(*m_device, m_allocator, encDesc);
    if (step.IsErr()) {
        return step.GetError();
    }

    rhi::RenderPassColorAttachment colorAtt{};
    colorAtt.view = gpuSlot.view;
    colorAtt.loadOp = rhi::LoadOp::Clear;
    colorAtt.storeOp = rhi::StoreOp::Store;
    colorAtt.clearValue = clearColor;
    rhi::RenderPassDesc passDesc{};
    passDesc.label = R2D_LABEL("Runtime2D.OffscreenTargetPass");
    passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);

    uint32_t recordedDraws = 0u;
    step = enc.BeginRenderPass(passDesc);
    if (step.IsOk() && drawContent && !batches.IsEmpty()) {
        Result<render::BatchSubmitResult> rec = batcher.RecordDraws(enc);
        if (rec.IsErr()) {
            step = rec.GetError();
        } else {
            recordedDraws = rec.Value().drawCallsEncoded;
        }
    }
    if (step.IsOk()) {
        step = enc.EndRenderPass();
    }
    if (step.IsErr()) {
        enc.Abort();
        return step.GetError();
    }
    step = enc.FinishInto(gpuSlot.commands);
    if (!step) {
        return step;
    }
    const uint32_t index = m_impl->prefixCount++;
    m_impl->prefixSlots[index] = targetSlotIdx;
    m_impl->prefixColors[index] = targetTex;
    m_impl->prefixSegments[index] = {&gpuSlot.commands, index + 1u};
    gpuSlot.preparedRing = ringIdx;
    gpuSlot.prepared = true;
    for (const auto& up : gpuSlot.uploads.AsSpan()) {
        rhi::PlannedUploadDesc desc{};
        desc.segmentIndex = index;
        desc.uploadIndex = static_cast<uint32_t>(m_impl->prefixUploads.Size());
        desc.handleRaw = up.buffer.value;
        desc.byteOffset = up.offset;
        desc.byteSize = up.bytes.Size();
        (void)m_impl->prefixUploads.TryPushBack(desc);
    }
    if (outDrawCalls != nullptr) {
        *outDrawCalls = recordedDraws;
    }
    return Result<void>::Success();
}

Result<rhi::SubmissionToken> Renderer2D::SubmitPreparedOffscreenTarget(rhi::TextureHandle targetTex) noexcept {
    if (m_impl == nullptr || !m_impl->submittingPrefix || m_impl->submittedPrefix >= m_impl->prefixCount ||
        m_impl->prefixColors[m_impl->submittedPrefix] != targetTex) {
        return MakeRendererError(ErrorCode::InvalidState, "offscreen target not preflighted in order", 94u);
    }
    auto& slot = m_impl->offscreenSlots[m_impl->prefixSlots[m_impl->submittedPrefix]];
    for (const auto& up : slot.uploads.AsSpan()) {
        const auto written = m_device->WriteBuffer(up.buffer, up.offset, up.bytes);
        if (!written) {
            return written.GetError();
        }
    }
    const auto sub = m_device->Submit(slot.commands);
    if (sub) {
        slot.ring[slot.preparedRing].inFlightToken = sub.Value();
        ++m_impl->submittedPrefix;
    }
    return sub;
}

void Renderer2D::DiscardPreparedOffscreenTargets() noexcept {
    if (m_impl == nullptr || m_impl->submittingPrefix) {
        return;
    }
    for (uint32_t i = 0u; i < m_impl->prefixCount; ++i) {
        m_impl->offscreenSlots[m_impl->prefixSlots[i]].prepared = false;
    }
    m_impl->prefixUploads.Clear();
    m_impl->submittedPrefix = 0u;
    m_impl->prefixCount = 0u;
    m_impl->pinnedFromSeq = UINT64_MAX;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void Renderer2D::FailNextOffscreenBindingForTest() const noexcept {
    if (m_impl != nullptr) {
        m_impl->failNextOffscreenBinding = true;
    }
}
#endif

} // namespace nova::runtime2d
