#pragma once

#include <stddef.h>
#include <stdint.h>

#include "camera2d_system.hpp"
#include "canvas_composer.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "vfx.hpp"

namespace nova::vfx::adapter2d {

inline constexpr size_t kMaxTrailVerticesU16 = 65535u;
inline constexpr size_t kMaxTrailPointsU16 = kMaxTrailVerticesU16 / 2u;
inline constexpr size_t kMaxTrailIndicesU16 = (kMaxTrailPointsU16 - 1u) * 6u;

static_assert(kMaxTrailPointsU16 * 2u <= kMaxTrailVerticesU16,
              "kMaxTrailPointsU16 vertex count must fit in uint16_t index space");
static_assert((kMaxTrailPointsU16 + 1u) * 2u > kMaxTrailVerticesU16,
              "kMaxTrailPointsU16 must be the exact maximum uint16_t-addressable ribbon point count");
static_assert(sizeof(render::Instance2D) == 48u && sizeof(render::Vertex2D) == 20u,
              "Renderer2D channel layouts must remain ABI-stable");

struct OutputBindingOverride2D {
    uint32_t instanceGeneration = 0u;
    uint32_t emitterIndex = 0u;
    uint32_t outputIndex = 0u;
    OutputConfig config{};
};

// Domain extraction context passed via RenderExtractionContext::userData (FX-04).
// Bridges VFX Core (nova_vfx) -> Renderer2D (Graphics2D / CanvasComposer) with zero reverse dependency.
struct Canvas2DExtractionContext {
    render::Graphics2D* graphics = nullptr;
    const render::CanvasComposer* composer = nullptr;
    uint16_t worldCanvasId = 1u;
    uint16_t screenCanvasId = 2u;
    rhi::TextureHandle fallbackTexture{};
    rhi::SamplerHandle fallbackSampler{};
    rhi::RenderPipelineHandle fallbackInstancedPipeline{};
    rhi::RenderPipelineHandle fallbackMeshPipeline{};
    // Optional per-BlendMode fallback pipelines (0=Alpha..4=Multiply); invalid entries fall back to generic default.
    FixedArray<rhi::RenderPipelineHandle, static_cast<size_t>(BlendMode::Count)> fallbackInstancedPipelines{};
    FixedArray<rhi::RenderPipelineHandle, static_cast<size_t>(BlendMode::Count)> fallbackMeshPipelines{};

    // Optional per-(instanceGeneration, emitterIndex, outputIndex) resource overrides & device-lost gate.
    const OutputBindingOverride2D* outputOverrides = nullptr;
    uint32_t outputOverrideCount = 0u;
    bool deviceLost = false;

    // Viewport coarse culling inputs (C11-01 CameraView2D or explicit screen logical rect).
    bool enableViewportCulling = true;
    const camera::CameraView2D* worldCameraView = nullptr;
    bool hasExplicitViewportRect = false;
    Rect2 explicitViewportRect{};
    bool clipRectInPhysicalPixels = false;

    uint32_t quadBatchesSubmitted = 0u;
    uint32_t quadInstancesSubmitted = 0u;
    uint32_t trailMeshesSubmitted = 0u;
    uint32_t trailVerticesSubmitted = 0u;
    uint32_t trailIndicesSubmitted = 0u;
    uint32_t gpuRecordCalls = 0u;

    uint32_t outputsEvaluated = 0u;
    uint32_t outputsCulled = 0u;
    uint32_t outputsConservativeDrawn = 0u;
    uint32_t outputsSkippedDeviceLost = 0u;
    uint32_t degenerateQuadsSkipped = 0u;
    uint32_t degenerateTrailPointsSkipped = 0u;
    uint64_t particlesTraversed = 0u;
    uint64_t trailPointsTraversed = 0u;
    uint64_t quadUploadBytes = 0u;
    uint64_t trailVertexUploadBytes = 0u;
    uint64_t trailIndexUploadBytes = 0u;
    double estimatedQuadCoveragePx2 = 0.0;
    double estimatedTrailCoveragePx2 = 0.0;

    [[nodiscard]] uint64_t TotalUploadBytes() const noexcept {
        return quadUploadBytes + trailVertexUploadBytes + trailIndexUploadBytes;
    }
    [[nodiscard]] double TotalEstimatedCoveragePx2() const noexcept {
        return estimatedQuadCoveragePx2 + estimatedTrailCoveragePx2;
    }

    void ResetStats() noexcept {
        quadBatchesSubmitted = 0u;
        quadInstancesSubmitted = 0u;
        trailMeshesSubmitted = 0u;
        trailVerticesSubmitted = 0u;
        trailIndicesSubmitted = 0u;
        gpuRecordCalls = 0u;
        outputsEvaluated = 0u;
        outputsCulled = 0u;
        outputsConservativeDrawn = 0u;
        outputsSkippedDeviceLost = 0u;
        degenerateQuadsSkipped = 0u;
        degenerateTrailPointsSkipped = 0u;
        particlesTraversed = 0u;
        trailPointsTraversed = 0u;
        quadUploadBytes = 0u;
        trailVertexUploadBytes = 0u;
        trailIndexUploadBytes = 0u;
        estimatedQuadCoveragePx2 = 0.0;
        estimatedTrailCoveragePx2 = 0.0;
    }
};

// Pluggable IEffectOutput adapter emitting 48B Instance2D quads via Graphics2D::DrawInstances (FX-04).
class CanvasQuadOutput2D final : public IEffectOutput {
public:
    CanvasQuadOutput2D() noexcept = default;
    ~CanvasQuadOutput2D() override = default;
    CanvasQuadOutput2D(const CanvasQuadOutput2D&) = delete;
    CanvasQuadOutput2D& operator=(const CanvasQuadOutput2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity = 256u) noexcept;
    void Reset() noexcept {
        m_scratchInstances.Reset();
        m_initialized = false;
    }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    [[nodiscard]] OutputType Type() const noexcept override { return OutputType::CanvasQuad; }
    [[nodiscard]] Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                          RenderExtractionContext& ctx) noexcept override;
    [[nodiscard]] Result<void> RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                         RenderContext& ctx) noexcept override;

private:
    Array<render::Instance2D> m_scratchInstances;
    bool m_initialized = false;
};

// Pluggable IEffectOutput adapter emitting 20B indexed Vertex2D ribbon trails via Graphics2D::DrawMesh (FX-04).
class CanvasTrailOutput2D final : public IEffectOutput {
public:
    CanvasTrailOutput2D() noexcept = default;
    ~CanvasTrailOutput2D() override = default;
    CanvasTrailOutput2D(const CanvasTrailOutput2D&) = delete;
    CanvasTrailOutput2D& operator=(const CanvasTrailOutput2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialPointCapacity = 64u) noexcept;
    void Reset() noexcept {
        m_scratchPoints.Reset();
        m_scratchVertices.Reset();
        m_scratchIndices.Reset();
        m_initialized = false;
    }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    [[nodiscard]] OutputType Type() const noexcept override { return OutputType::CanvasTrail; }
    [[nodiscard]] Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                                          RenderExtractionContext& ctx) noexcept override;
    [[nodiscard]] Result<void> RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                         RenderContext& ctx) noexcept override;

private:
    struct SanitizedTrailPoint {
        Vec2 position{};
        float width = 0.0f;
        uint32_t colorRGBA = 0xFFFFFFFFu;
    };

    Array<SanitizedTrailPoint> m_scratchPoints;
    Array<render::Vertex2D> m_scratchVertices;
    Array<uint16_t> m_scratchIndices;
    bool m_initialized = false;
};

} // namespace nova::vfx::adapter2d
