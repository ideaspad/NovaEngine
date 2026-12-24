#pragma once

#include <stdint.h>

#include "analytic/analytic_types.hpp"
#include "camera2d_system.hpp"
#include "canvas_composer.hpp"
#include "commands/command_encoder.hpp"
#include "compute/compute_kernels.hpp"
#include "compute/compute_plan.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "vfx.hpp"

namespace nova::runtime2d {

// Unified presentation VFX execution path shared across P17 (Analytic) and P19 (Compute).
enum class VfxExecutionPath : uint8_t {
    Cpu = 0u,
    AnalyticGpu = 1u,
    ComputeGpu = 2u,
};

// Dynamic simulation-space override applied transactionally to a playing VFX instance.
enum class VfxSimSpaceOverride : uint8_t {
    Authored = 0u,
    ForceLocal = 1u,
    ForceWorld = 2u,
};

// Quad orientation mode for CPU/canvas quad extraction.
enum class VfxQuadAlignmentMode : uint8_t {
    Billboard = 0u,
    VelocityStretched = 1u,
};

// Velocity-aligned stretched billboard parameters (strictly zero-STL POD).
struct VfxStretchedBillboardParams {
    VfxQuadAlignmentMode mode = VfxQuadAlignmentMode::Billboard;
    float velocityStretchScale = 0.0f;
    float lengthScale = 1.0f;
    float minStretchRatio = 1.0f;
    float maxStretchRatio = 16.0f;
    float minSpeedThreshold = 1e-3f;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] bool IsEnabled() const noexcept {
        return mode == VfxQuadAlignmentMode::VelocityStretched && IsValid();
    }
    [[nodiscard]] vfx::analytic::AnalyticStretchConfig ToAnalyticConfig(float referenceBaseLength = 1.0f) const noexcept;
    [[nodiscard]] vfx::compute::ComputeStretchBillboardConfig ToComputeConfig(
        float referenceBaseLength = 1.0f) const noexcept;
};

// Unified flipbook / sprite-sheet atlas frame-stepping parameters (strictly zero-STL POD).
// Matches Wave 1 Analytic (AnalyticFlipbookConfig) and Wave 3 Compute (ComputeFlipbookConfig) bit-consistently.
struct VfxFlipbookParams {
    uint16_t cols = 1u;
    uint16_t rows = 1u;
    uint16_t frameCount = 1u;
    float fps = 0.0f;
    uint16_t startFrame = 0u;
    bool loop = true;
    bool useFps = false;
    bool randomStart = false;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] bool IsActive() const noexcept { return IsValid() && (cols > 1u || rows > 1u); }
    [[nodiscard]] vfx::analytic::AnalyticFlipbookConfig ToAnalyticConfig() const noexcept;
    [[nodiscard]] vfx::compute::ComputeFlipbookConfig ToComputeConfig() const noexcept;
};

// Evaluated flipbook cell & clamped UV bounds matching Wave 1 Analytic and Wave 3 Compute evaluators.
struct VfxFlipbookEvalResult {
    bool active = false;
    uint32_t frameIndex = 0u;
    uint32_t cellIndex = 0u;
    uint32_t col = 0u;
    uint32_t row = 0u;
    Vec2 uvMin{0.0f, 0.0f};
    Vec2 uvMax{1.0f, 1.0f};
};

// Bit-consistent flipbook UV evaluation matching Analytic GPU & Compute GPU shaders.
// Fails closed (returns inactive [0,1]x[0,1] rect) on zero/invalid grid; clamps cell UVs strictly to [0,1].
[[nodiscard]] VfxFlipbookEvalResult EvaluateVfxFlipbook(const VfxFlipbookParams& params, float ageSec,
                                                        float normalizedAge, uint64_t instanceSeed = 0u,
                                                        uint64_t emitterId = 0u, uint64_t birthSeq = 0u) noexcept;

// Transforms a local [0,1] corner UV into the evaluated flipbook cell rect with strict [0,1] clamping.
[[nodiscard]] Vec2 ApplyVfxFlipbookUv(const VfxFlipbookEvalResult& eval, Vec2 cornerUv) noexcept;

// Transactional per-instance (and optional per-emitter) runtime parameter override.
struct VfxRuntimeParamOverride {
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint32_t emitterIndex = UINT32_MAX; // UINT32_MAX applies to all emitters of the instance.
    uint32_t tintColorRGBA = 0xFFFFFFFFu;
    float emissionRateScale = 1.0f;
    float uniformScale = 1.0f;
    uint32_t pendingBurstCount = 0u;
    VfxSimSpaceOverride simSpace = VfxSimSpaceOverride::Authored;
    VfxStretchedBillboardParams stretch{};
    VfxFlipbookParams flipbook{};

    [[nodiscard]] bool IsValid() const noexcept;
};

// Exact RGBA8 channel-wise tint multiplication matching VfxSystem (rounded half-up).
[[nodiscard]] uint32_t MultiplyVfxTintRGBA8(uint32_t colorRGBA, uint32_t tintRGBA) noexcept;

// Honest reason code when an Auto or GPU-capable instance routes to CPU or rejects GPU.
enum class VfxFallbackReason : uint8_t {
    None = 0u,
    AuthoredCpuOnly = 1u,
    BackendUnbound = 2u,
    ComputeDisabled = 3u,
    UnsupportedBackend = 4u,
    MissingComputeFeature = 5u,
    MissingStorageBuffer = 6u,
    MissingShaderVariant = 7u,
    UnsupportedAssetShape = 8u,
    AnalyticStatefulModule = 9u,
    TextureExtentExceeded = 10u,
    DeviceLost = 11u,
    BudgetExceeded = 12u,
};

[[nodiscard]] const char* VfxFallbackReasonName(VfxFallbackReason reason) noexcept;

// Per-instance execution telemetry reporting actual GPU vs CPU path honestly.
struct VfxInstanceExecutionTelemetry {
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint64_t deviceGeneration = 0u;
    VfxExecutionPath actualPath = VfxExecutionPath::Cpu;
    bool isHybridMultiNode = false;
    uint32_t totalNodeCount = 0u;
    uint32_t activeEmitterCount = 0u;
    uint32_t gpuNodeCount = 0u;
    uint32_t analyticNodeCount = 0u;
    uint32_t cpuNodeCount = 0u;
    uint32_t quadOutputCount = 0u;
    uint32_t stretchedBillboardOutputCount = 0u;
    uint32_t trailOutputCount = 0u;
    uint32_t gpuImageOutputCount = 0u;
    uint32_t aliveParticles = 0u;
    uint32_t trailPointCount = 0u;
    uint64_t acceptedSpawns = 0u;
    uint64_t droppedSpawns = 0u;
    uint64_t committedStep = 0u;
    uint32_t gpuDispatchesThisStep = 0u;
    uint32_t cameraReuseCount = 0u;
    VfxFallbackReason fallbackReason = VfxFallbackReason::None;
    bool deviceLost = false;
};

// Transactional per-instance runtime parameter override store (stage -> commit or rollback).
// Rolling back staged mutations never breaks playback generation or leaks entries/handles.
class VfxRuntimeOverrideTable {
public:
    VfxRuntimeOverrideTable() noexcept = default;
    ~VfxRuntimeOverrideTable() = default;
    VfxRuntimeOverrideTable(const VfxRuntimeOverrideTable&) = delete;
    VfxRuntimeOverrideTable& operator=(const VfxRuntimeOverrideTable&) = delete;
    VfxRuntimeOverrideTable(VfxRuntimeOverrideTable&&) noexcept = default;
    VfxRuntimeOverrideTable& operator=(VfxRuntimeOverrideTable&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity = 32u) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<void> StageOverride(const VfxRuntimeParamOverride& overrideParams) noexcept;
    [[nodiscard]] Result<void> StageExplicitBurst(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                                  uint32_t burstCount) noexcept;
    [[nodiscard]] Result<void> StageSimSpace(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                             VfxSimSpaceOverride simSpace) noexcept;
    [[nodiscard]] Result<void> StageFlipbook(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                             const VfxFlipbookParams& flipbook) noexcept;
    [[nodiscard]] Result<void> StageStretch(uint64_t instanceId, uint32_t playGeneration, uint32_t emitterIndex,
                                            const VfxStretchedBillboardParams& stretch) noexcept;
    [[nodiscard]] Result<uint32_t> CommitStaged() noexcept;
    void RollbackStaged() noexcept;

    void RemoveInstance(uint64_t instanceId, uint32_t playGeneration) noexcept;
    [[nodiscard]] uint32_t ConsumeExplicitBurst(uint64_t instanceId, uint32_t playGeneration,
                                                uint32_t emitterIndex = UINT32_MAX) noexcept;

    [[nodiscard]] const VfxRuntimeParamOverride* FindCommitted(uint64_t instanceId, uint32_t playGeneration,
                                                               uint32_t emitterIndex = UINT32_MAX) const noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool HasStagedChanges() const noexcept { return !m_staged.IsEmpty(); }
    [[nodiscard]] uint32_t CommittedCount() const noexcept { return static_cast<uint32_t>(m_committed.Size()); }
    [[nodiscard]] uint32_t StagedCount() const noexcept { return static_cast<uint32_t>(m_staged.Size()); }
    [[nodiscard]] uint64_t CommitRevision() const noexcept { return m_commitRevision; }

private:
    [[nodiscard]] size_t FindIndex(const Array<VfxRuntimeParamOverride>& table, uint64_t instanceId,
                                   uint32_t playGeneration, uint32_t emitterIndex) const noexcept;

    AllocatorContext m_allocator{};
    bool m_initialized = false;
    uint64_t m_commitRevision = 0u;
    Array<VfxRuntimeParamOverride> m_committed;
    Array<VfxRuntimeParamOverride> m_staged;
};

// Lightweight POD segment reference for CanvasAnalyticOutput2D (avoids hard link on nova_vfx_analytic
// from legacy standalone CPU-only test targets while staying 1:1 with AnalyticDrawSegment).
struct VfxAnalyticSegmentRef {
    uint32_t pageIndex = 0u;
    rhi::BufferHandle birthBuffer{};
    uint32_t firstSlot = 0u;
    uint32_t instanceCount = 0u;
    uint64_t byteOffset = 0u;
    uint32_t batchStateKey = 0u;
    bool usesCompactPage = false;
};

// Ordered analytic GPU draw submission for one emitter output (Quad or SharedMesh).
// Never converts 64 B birth records into per-frame 48 B CPU Instance2D.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(16) on AnalyticFrameUniforms
#endif
struct VfxAnalyticCanvasSubmission {
    uint16_t viewportId = 1u;
    uint64_t worldKey = 0u;
    uint64_t completedStep = 0u;
    uint64_t birthPageDeviceGeneration = 1u;
    uint64_t birthPageBufferByteSize = 0u;
    vfx::SimMode requestedMode = vfx::SimMode::Auto;
    bool hasEquivalentCpuPath = true;
    bool requiresHistoryOrFeedback = false;
    bool requiresCurveTexture = true;
    bool requireRngSeqAttributes = true;
    uint32_t maxLiveAgeSteps = 1024u;
    vfx::CanvasTarget canvasTarget = vfx::CanvasTarget::WorldCanvas;
    vfx::EmitterBounds2D worldBounds{};
    vfx::analytic::AnalyticGeometrySlice geometry{};
    rhi::TextureHandle curveTexture{};
    rhi::SamplerHandle curveSampler{};
    uint32_t curveTableWidth = vfx::analytic::kAnalyticCurveTableWidth;
    uint32_t curveTableHeight = vfx::analytic::kAnalyticCurveDefaultHeight;
    rhi::RenderPipelineHandle pipeline{};
    const rhi::VertexLayoutDesc* vertexLayout = nullptr;
    Span<const rhi::BindGroupHandle> bindGroups{};
    Span<const VfxAnalyticSegmentRef> segments{};
    uint64_t birthUploadBytes = 0u;
    uint64_t compactUploadBytes = 0u;
    bool usedCompaction = false;
    vfx::analytic::AnalyticFrameUniforms uniforms{};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

struct VfxAnalyticCanvasResult {
    VfxExecutionPath resolvedPath = VfxExecutionPath::Cpu;
    vfx::analytic::AnalyticRoutingResult routing{};
    bool culled = false;
    uint32_t segmentsRecorded = 0u;
    uint32_t instancesRecorded = 0u;
    uint64_t birthUploadBytes = 0u;
    uint64_t compactUploadBytes = 0u;
};

// Explicit per-(instanceGeneration, emitterIndex, outputIndex) resource override entry.
// Avoids sharing a single flat override table across multiple instances or emitters.
struct VfxOutputBindingOverride {
    uint32_t instanceGeneration = 0u;
    uint32_t emitterIndex = 0u;
    uint32_t outputIndex = 0u;
    vfx::OutputConfig config{};
    vfx::VfxKey textureKey{};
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

    // Same-device replacement only. The candidate upload has already succeeded.
    // A new device always stages a full rebuild from the original keys.
    void RebindTexture(StringView key, rhi::TextureHandle texture) noexcept;

    // Removes bindings belonging to one retired instance generation without affecting other live instances.
    void ClearBindingsForGeneration(uint32_t instanceGeneration) noexcept;

    // Resets all active and staged device bindings when a device generation is retired.
    void ResetForDeviceGeneration(uint64_t nextDeviceGeneration, vfx::VfxSystem* vfxSystem = nullptr) noexcept;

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

    // P17 Analytic GPU particle capabilities and per-frame diagnostic counters (consumed by P22).
    vfx::analytic::AnalyticDeviceCapabilities analyticCaps{};
    uint32_t analyticOutputsEvaluated = 0u;
    uint32_t analyticOutputsCulled = 0u;
    uint32_t analyticDrawSegmentsSubmitted = 0u;
    uint32_t analyticInstancesSubmitted = 0u;
    uint64_t analyticBirthUploadBytes = 0u;
    uint64_t analyticCompactUploadBytes = 0u;
    uint32_t analyticCompactPagesUsed = 0u;
    uint32_t analyticFallbackToCpuCount = 0u;
    uint32_t analyticForceGpuRejectedCount = 0u;
    vfx::analytic::AnalyticRejectReason lastAnalyticRejectReason = vfx::analytic::AnalyticRejectReason::None;

    // P19 Stateful GPU Compute particle capabilities and per-frame diagnostic counters (consumed by P22/P24).
    vfx::compute::ComputeDeviceCapabilities computeCaps{};
    uint32_t computeOutputsEvaluated = 0u;
    uint32_t computeDirectDrawsSubmitted = 0u;
    uint32_t computeIndirectDrawsSubmitted = 0u;
    uint32_t computeTrailDrawsSubmitted = 0u;
    uint32_t computeEmptyInstanceVertexCost = 0u;
    uint32_t computeFallbackToCpuCount = 0u;
    uint32_t computeForceGpuRejectedCount = 0u;
    uint64_t computeStateUploadBytes = 0u;
    vfx::compute::ComputeExclusionReason lastComputeExclusion = vfx::compute::ComputeExclusionReason::None;

    // An offscreen world camera must not duplicate screen-space output.
    bool worldOutputsOnly = false;

    // Optional committed dynamic runtime parameter overrides (tint, scale, stretch billboard, flipbook, space toggle).
    const VfxRuntimeOverrideTable* runtimeOverrides = nullptr;
    uint64_t flipbookInstanceSeed = 0u;
    uint32_t stretchedQuadsSubmitted = 0u;
    uint32_t flipbookQuadsSubmitted = 0u;

    [[nodiscard]] uint64_t TotalUploadBytes() const noexcept {
        return quadUploadBytes + trailVertexUploadBytes + trailIndexUploadBytes + analyticBirthUploadBytes +
               analyticCompactUploadBytes + computeStateUploadBytes;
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
        analyticOutputsEvaluated = 0u;
        analyticOutputsCulled = 0u;
        analyticDrawSegmentsSubmitted = 0u;
        analyticInstancesSubmitted = 0u;
        analyticBirthUploadBytes = 0u;
        analyticCompactUploadBytes = 0u;
        analyticCompactPagesUsed = 0u;
        analyticFallbackToCpuCount = 0u;
        analyticForceGpuRejectedCount = 0u;
        lastAnalyticRejectReason = vfx::analytic::AnalyticRejectReason::None;
        computeOutputsEvaluated = 0u;
        computeDirectDrawsSubmitted = 0u;
        computeIndirectDrawsSubmitted = 0u;
        computeTrailDrawsSubmitted = 0u;
        computeEmptyInstanceVertexCost = 0u;
        computeFallbackToCpuCount = 0u;
        computeForceGpuRejectedCount = 0u;
        computeStateUploadBytes = 0u;
        lastComputeExclusion = vfx::compute::ComputeExclusionReason::None;
        stretchedQuadsSubmitted = 0u;
        flipbookQuadsSubmitted = 0u;
    }
};

class CanvasQuadOutput2D final : public vfx::IEffectOutput {
public:
    CanvasQuadOutput2D() noexcept = default;
    ~CanvasQuadOutput2D() override = default;
    CanvasQuadOutput2D(const CanvasQuadOutput2D&) = delete;
    CanvasQuadOutput2D& operator=(const CanvasQuadOutput2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity = 256u) noexcept;
    void Reset() noexcept {
        m_scratchInstances.Reset();
        m_flipbook = VfxFlipbookParams{};
    }

    // Configures default flipbook parameters applied when no per-instance runtime override supplies one.
    // Fails closed without mutating stored params on invalid grid/FPS.
    [[nodiscard]] Result<void> SetFlipbookParams(const VfxFlipbookParams& params) noexcept;
    [[nodiscard]] const VfxFlipbookParams& FlipbookParams() const noexcept { return m_flipbook; }

    [[nodiscard]] vfx::OutputType Type() const noexcept override { return vfx::OutputType::CanvasQuad; }
    [[nodiscard]] Result<void> ExtractCPU(const vfx::ParticleBufferSoA& particles, const vfx::EffectInstanceState& inst,
                                          vfx::RenderExtractionContext& ctx) noexcept override;
    [[nodiscard]] Result<void> RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                                         vfx::RenderContext& ctx) noexcept override;

private:
    Array<render::Instance2D> m_scratchInstances;
    VfxFlipbookParams m_flipbook{};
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

// P17 Analytic GPU particle canvas output adapter (Quad & SharedMesh dual-stream indexed-instanced path).
// Hands off cleanly to P19 (ComputeGpu) which may extend VfxCanvasExtractionContext / add CanvasComputeOutput2D.
class CanvasAnalyticOutput2D {
public:
    CanvasAnalyticOutput2D() noexcept = default;
    ~CanvasAnalyticOutput2D() = default;
    CanvasAnalyticOutput2D(const CanvasAnalyticOutput2D&) = delete;
    CanvasAnalyticOutput2D& operator=(const CanvasAnalyticOutput2D&) = delete;
    CanvasAnalyticOutput2D(CanvasAnalyticOutput2D&&) noexcept = default;
    CanvasAnalyticOutput2D& operator=(CanvasAnalyticOutput2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialSegmentCapacity = 32u) noexcept;
    void Reset() noexcept {
        m_lastRecordedSegments.Reset();
        m_initialized = false;
    }

    // Evaluates routing (Auto/CpuOnly/ForceGpu), viewport culling (including viewport-2 full-cull),
    // layout/curve-slot/range preflight, and optionally records dual-stream DrawIndexed commands to `encoder`.
    [[nodiscard]] Result<void> RecordAnalytic(const VfxAnalyticCanvasSubmission& submission,
                                              VfxCanvasExtractionContext& domainCtx, rhi::CommandEncoder* encoder,
                                              VfxAnalyticCanvasResult& outResult) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] Span<const VfxAnalyticSegmentRef> LastRecordedSegments() const noexcept {
        return m_lastRecordedSegments.AsSpan();
    }

private:
    Array<VfxAnalyticSegmentRef> m_lastRecordedSegments;
    bool m_initialized = false;
};

// P19 Stateful GPU Compute particle canvas output submission & result (Direct & Single-Indirect).
struct VfxComputeCanvasSubmission {
    uint64_t expectedLayoutDigest = 0u;
    vfx::SimMode requestedMode = vfx::SimMode::Auto;
    bool hasEquivalentCpuPath = true;
    bool preferIndirectDraw = true;
    bool isTrailStrip = false;
    vfx::CanvasTarget canvasTarget = vfx::CanvasTarget::WorldCanvas;
    rhi::RenderPipelineHandle pipeline{};
    rhi::BufferHandle quadVertexBuffer{};
    uint64_t quadVertexOffset = 0u;
    uint64_t quadVertexBytes = 0u;
    rhi::BufferHandle quadIndexBuffer{};
    uint64_t quadIndexOffset = 0u;
    rhi::IndexFormat quadIndexFormat = rhi::IndexFormat::Uint16;
    Span<const rhi::BindGroupHandle> bindGroups{};
    vfx::compute::ComputeDirectDrawDescriptor directDraw{};
    vfx::compute::ComputeIndirectDrawDescriptor indirectDraw{};
    uint64_t stateUploadBytes = 0u;
    // P24 formal compute variant & draw-stage consumption gates (backward-compatible defaults).
    bool hasComputeShaderVariant = true;
    bool requireComputeOutputBinding = true;
    uint32_t qualityTier = 3u;
};

struct VfxComputeCanvasResult {
    VfxExecutionPath resolvedPath = VfxExecutionPath::Cpu;
    vfx::compute::ComputeDrawMode drawMode = vfx::compute::ComputeDrawMode::None;
    vfx::compute::ComputeExclusionReason exclusionReason = vfx::compute::ComputeExclusionReason::None;
    uint32_t instancesSubmitted = 0u;
    uint32_t emptyInstanceVertexCost = 0u;
    bool recorded = false;
    bool vertexStageConsumedComputeOutput = false;
    uint32_t appliedQualityTier = 3u;
};

// P19 Stateful GPU Compute particle canvas output adapter (header-only dep on engine/vfx/compute/ types
// so CPU-only and P17-only targets link cleanly without nova_vfx_compute).
class CanvasComputeOutput2D {
public:
    CanvasComputeOutput2D() noexcept = default;
    ~CanvasComputeOutput2D() = default;
    CanvasComputeOutput2D(const CanvasComputeOutput2D&) = delete;
    CanvasComputeOutput2D& operator=(const CanvasComputeOutput2D&) = delete;
    CanvasComputeOutput2D(CanvasComputeOutput2D&&) noexcept = default;
    CanvasComputeOutput2D& operator=(CanvasComputeOutput2D&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialCapacity = 16u) noexcept;
    void Reset() noexcept {
        m_lastRecordedDirect.Reset();
        m_lastRecordedIndirect.Reset();
        m_initialized = false;
    }

    // Evaluates Compute capabilities (rejecting ForceGpu on unsupported backends), preflights
    // Direct or Single-Indirect descriptors & required barriers, and records draw commands.
    [[nodiscard]] Result<void> RecordCompute(const VfxComputeCanvasSubmission& submission,
                                             VfxCanvasExtractionContext& domainCtx, rhi::CommandEncoder* encoder,
                                             VfxComputeCanvasResult& outResult) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] Span<const vfx::compute::ComputeDirectDrawDescriptor> LastRecordedDirect() const noexcept {
        return m_lastRecordedDirect.AsSpan();
    }
    [[nodiscard]] Span<const vfx::compute::ComputeIndirectDrawDescriptor> LastRecordedIndirect() const noexcept {
        return m_lastRecordedIndirect.AsSpan();
    }

private:
    Array<vfx::compute::ComputeDirectDrawDescriptor> m_lastRecordedDirect;
    Array<vfx::compute::ComputeIndirectDrawDescriptor> m_lastRecordedIndirect;
    bool m_initialized = false;
};

} // namespace nova::runtime2d
