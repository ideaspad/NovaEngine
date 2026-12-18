#pragma once

#include <stdint.h>

#include "camera2d_system.hpp"
#include "canvas_composer.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "vfx.hpp"

namespace nova::runtime2d {

// Explicit per-(instanceGeneration, emitterIndex, outputIndex) resource override entry.
// Avoids sharing a single flat override table across multiple instances or emitters.
struct VfxOutputBindingOverride {
    uint32_t instanceGeneration = 0u;
    uint32_t emitterIndex = 0u;
    uint32_t outputIndex = 0u;
    vfx::OutputConfig config{};
};

// Descriptor for transactional device-rebuild resolution of one output slot.
struct VfxOutputBindingSpec {
    uint32_t instanceGeneration = 0u;
    uint32_t emitterIndex = 0u;
    uint32_t outputIndex = 0u;
    vfx::OutputConfig baseConfig{};
    vfx::VfxOutputResourceKeys resourceKeys{};
};

// Fallback resource keys resolved during device rebuild.
struct VfxOutputFallbackKeys {
    vfx::VfxKey textureKey{};
    vfx::VfxKey samplerKey{};
    vfx::VfxKey instancedPipelineKey{};
    vfx::VfxKey meshPipelineKey{};
};

// Device-rebuild resolver callbacks (pure C-style function pointers, zero STL).
// Returning an error (or invalid handle) fails the candidate rebuild while keeping DeviceLost state.
struct VfxOutputDeviceResolver {
    void* userData = nullptr;
    Result<rhi::TextureHandle> (*resolveTexture)(void* userData, StringView key, vfx::OutputType type) noexcept =
        nullptr;
    Result<rhi::SamplerHandle> (*resolveSampler)(void* userData, StringView key, vfx::OutputType type) noexcept =
        nullptr;
    Result<rhi::RenderPipelineHandle> (*resolvePipeline)(void* userData, StringView key,
                                                         vfx::OutputType type) noexcept = nullptr;
};

enum class VfxDeviceOutputState : uint8_t {
    Ready = 0u,
    DeviceLost = 1u,
    RebuildStaged = 2u,
};

// Transactional device resource table for VFX canvas outputs.
// - On device loss: stops stale-device submission and suspends new VFX emission while preserving live particles/trails.
// - On rebuild: resolves complete candidate fallbacks + per-(generation, emitter, output) bindings; if any handle
//   (including the final pipeline/output) fails, remains in DeviceLost state so callers can retry cleanly.
// - At frame boundary: atomically commits the staged set and resumes VFX emission.
class VfxOutputResourceSet {
public:
    VfxOutputResourceSet() noexcept = default;
    ~VfxOutputResourceSet() = default;
    VfxOutputResourceSet(const VfxOutputResourceSet&) = delete;
    VfxOutputResourceSet& operator=(const VfxOutputResourceSet&) = delete;
    VfxOutputResourceSet(VfxOutputResourceSet&&) noexcept = default;
    VfxOutputResourceSet& operator=(VfxOutputResourceSet&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint64_t initialDeviceGeneration = 1u) noexcept;
    void Reset() noexcept;

    void MarkDeviceLost(vfx::VfxSystem* vfxSystem = nullptr) noexcept;

    [[nodiscard]] Result<void> StageRebuild(uint64_t nextDeviceGeneration, const VfxOutputFallbackKeys& fallbackKeys,
                                            Span<const VfxOutputBindingSpec> specs,
                                            const VfxOutputDeviceResolver& resolver) noexcept;

    [[nodiscard]] Result<void> CommitRebuildAtFrameBoundary(vfx::VfxSystem* vfxSystem = nullptr) noexcept;

    [[nodiscard]] const vfx::OutputConfig* FindBinding(uint32_t instanceGeneration, uint32_t emitterIndex,
                                                       uint32_t outputIndex,
                                                       vfx::OutputType expectedType) const noexcept;

    [[nodiscard]] VfxDeviceOutputState State() const noexcept { return m_state; }
    [[nodiscard]] bool IsDeviceLost() const noexcept { return m_state != VfxDeviceOutputState::Ready; }
    [[nodiscard]] bool HasStagedRebuild() const noexcept { return m_state == VfxDeviceOutputState::RebuildStaged; }
    [[nodiscard]] uint64_t ActiveDeviceGeneration() const noexcept { return m_activeDeviceGeneration; }
    [[nodiscard]] const Error& LastRebuildError() const noexcept { return m_lastRebuildError; }

    [[nodiscard]] rhi::TextureHandle FallbackTexture() const noexcept { return m_fallbackTexture; }
    [[nodiscard]] rhi::SamplerHandle FallbackSampler() const noexcept { return m_fallbackSampler; }
    [[nodiscard]] rhi::RenderPipelineHandle FallbackInstancedPipeline() const noexcept {
        return m_fallbackInstancedPipeline;
    }
    [[nodiscard]] rhi::RenderPipelineHandle FallbackMeshPipeline() const noexcept { return m_fallbackMeshPipeline; }
    [[nodiscard]] Span<const VfxOutputBindingOverride> ActiveBindings() const noexcept { return m_activeBindings.AsSpan(); }

private:
    AllocatorContext m_allocator{};
    bool m_initialized = false;
    VfxDeviceOutputState m_state = VfxDeviceOutputState::Ready;
    uint64_t m_activeDeviceGeneration = 0u;
    Error m_lastRebuildError{};

    rhi::TextureHandle m_fallbackTexture{};
    rhi::SamplerHandle m_fallbackSampler{};
    rhi::RenderPipelineHandle m_fallbackInstancedPipeline{};
    rhi::RenderPipelineHandle m_fallbackMeshPipeline{};
    Array<VfxOutputBindingOverride> m_activeBindings;

    uint64_t m_stagedDeviceGeneration = 0u;
    rhi::TextureHandle m_stagedFallbackTexture{};
    rhi::SamplerHandle m_stagedFallbackSampler{};
    rhi::RenderPipelineHandle m_stagedFallbackInstancedPipeline{};
    rhi::RenderPipelineHandle m_stagedFallbackMeshPipeline{};
    Array<VfxOutputBindingOverride> m_stagedBindings;
};

// Domain extraction context bridging VfxSystem -> Graphics2D/CanvasComposer inside engine/runtime_2d.
struct VfxCanvasExtractionContext {
    render::Graphics2D* graphics = nullptr;
    const render::CanvasComposer* composer = nullptr;
    uint16_t worldCanvasId = 1u;
    uint16_t screenCanvasId = 2u;
    rhi::TextureHandle fallbackTexture{};
    rhi::SamplerHandle fallbackSampler{};
    rhi::RenderPipelineHandle fallbackInstancedPipeline{};
    rhi::RenderPipelineHandle fallbackMeshPipeline{};
    const vfx::OutputConfig* overrideOutputs = nullptr;
    uint32_t overrideOutputCount = 0u;
    uint32_t currentOutputIndex = 0u;

    // Formal per-(instanceGeneration, emitterIndex, outputIndex) resource resolution & device-lost gate.
    const VfxOutputResourceSet* outputSet = nullptr;
    const VfxOutputBindingOverride* outputOverrides = nullptr;
    uint32_t outputOverrideCount = 0u;
    bool deviceLost = false;

    // Viewport coarse culling inputs (C11-01 CameraView2D or explicit screen logical rect).
    bool enableViewportCulling = true;
    const camera::CameraView2D* worldCameraView = nullptr;
    bool hasExplicitViewportRect = false;
    Rect2 explicitViewportRect{};
    bool clipRectInPhysicalPixels = false;

    // Submission, culling, traversal, upload-byte, and estimated pixel-coverage cost counters.
    uint32_t quadBatchesSubmitted = 0u;
    uint32_t quadInstancesSubmitted = 0u;
    uint32_t trailMeshesSubmitted = 0u;
    uint32_t trailVerticesSubmitted = 0u;
    uint32_t trailIndicesSubmitted = 0u;

    uint32_t outputsEvaluated = 0u;
    uint32_t outputsCulled = 0u;
    uint32_t outputsConservativeDrawn = 0u;
    uint32_t outputsSkippedDeviceLost = 0u;
    uint64_t particlesTraversed = 0u;
    uint64_t trailPointsTraversed = 0u;
    uint64_t quadUploadBytes = 0u;
    uint64_t trailVertexUploadBytes = 0u;
    uint64_t trailIndexUploadBytes = 0u;
    double estimatedQuadCoveragePx2 = 0.0;
    double estimatedTrailCoveragePx2 = 0.0;

    // Built-in pipelines by blend mode. Explicit per-output material bindings take precedence.
    FixedArray<rhi::RenderPipelineHandle, static_cast<size_t>(vfx::BlendMode::Count)> fallbackInstancedPipelines{};
    FixedArray<rhi::RenderPipelineHandle, static_cast<size_t>(vfx::BlendMode::Count)> fallbackMeshPipelines{};

    [[nodiscard]] uint64_t TotalUploadBytes() const noexcept {
        return quadUploadBytes + trailVertexUploadBytes + trailIndexUploadBytes;
    }
    [[nodiscard]] double TotalEstimatedCoveragePx2() const noexcept {
        return estimatedQuadCoveragePx2 + estimatedTrailCoveragePx2;
    }

    void ResetStats() noexcept {
        currentOutputIndex = 0u;
        quadBatchesSubmitted = 0u;
        quadInstancesSubmitted = 0u;
        trailMeshesSubmitted = 0u;
        trailVerticesSubmitted = 0u;
        trailIndicesSubmitted = 0u;
        outputsEvaluated = 0u;
        outputsCulled = 0u;
        outputsConservativeDrawn = 0u;
        outputsSkippedDeviceLost = 0u;
        particlesTraversed = 0u;
        trailPointsTraversed = 0u;
        quadUploadBytes = 0u;
        trailVertexUploadBytes = 0u;
        trailIndexUploadBytes = 0u;
        estimatedQuadCoveragePx2 = 0.0;
        estimatedTrailCoveragePx2 = 0.0;
    }
};

class CanvasQuadOutput2D final : public vfx::IEffectOutput {
public:
    CanvasQuadOutput2D() noexcept = default;
    ~CanvasQuadOutput2D() override = default;
    CanvasQuadOutput2D(const CanvasQuadOutput2D&) = delete;
    CanvasQuadOutput2D& operator=(const CanvasQuadOutput2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity = 256u) noexcept;
    void Reset() noexcept { m_scratchInstances.Reset(); }

    [[nodiscard]] vfx::OutputType Type() const noexcept override { return vfx::OutputType::CanvasQuad; }
    [[nodiscard]] Result<void> ExtractCPU(const vfx::ParticleBufferSoA& particles, const vfx::EffectInstanceState& inst,
                                          vfx::RenderExtractionContext& ctx) noexcept override;
    [[nodiscard]] Result<void> RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                         vfx::RenderContext& ctx) noexcept override;

private:
    Array<render::Instance2D> m_scratchInstances;
    bool m_initialized = false;
};

class CanvasTrailOutput2D final : public vfx::IEffectOutput {
public:
    CanvasTrailOutput2D() noexcept = default;
    ~CanvasTrailOutput2D() override = default;
    CanvasTrailOutput2D(const CanvasTrailOutput2D&) = delete;
    CanvasTrailOutput2D& operator=(const CanvasTrailOutput2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialPointCapacity = 64u) noexcept;
    void Reset() noexcept {
        m_scratchVertices.Reset();
        m_scratchIndices.Reset();
    }

    [[nodiscard]] vfx::OutputType Type() const noexcept override { return vfx::OutputType::CanvasTrail; }
    [[nodiscard]] Result<void> ExtractCPU(const vfx::ParticleBufferSoA& particles, const vfx::EffectInstanceState& inst,
                                          vfx::RenderExtractionContext& ctx) noexcept override;
    [[nodiscard]] Result<void> RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                         vfx::RenderContext& ctx) noexcept override;

private:
    Array<render::Vertex2D> m_scratchVertices;
    Array<uint16_t> m_scratchIndices;
    bool m_initialized = false;
};

} // namespace nova::runtime2d
