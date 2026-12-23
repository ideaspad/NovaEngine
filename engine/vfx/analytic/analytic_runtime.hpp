#pragma once

#include <stddef.h>
#include <stdint.h>

#include "analytic_birth_page.hpp"
#include "analytic_curve_table.hpp"
#include "analytic_eval.hpp"
#include "analytic_types.hpp"
#include "commands/command_encoder.hpp"
#include "data/nef1_format.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "math/rect2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "vfx_system.hpp"

namespace nova::vfx::analytic {

struct AnalyticRecordDrawParams {
    rhi::RenderPipelineHandle pipeline{};
    Span<const rhi::BindGroupHandle> bindGroups{};
    AnalyticGeometrySlice geometry{};
    Span<const AnalyticDrawSegment> segments{};
    uint64_t birthPageBufferByteSize = 0u;
    bool hasScissor = false;
    rhi::Rect2D scissor{};
};

struct AnalyticRecordStats {
    uint32_t segmentsRecorded = 0u;
    uint32_t instancesRecorded = 0u;
    uint32_t drawIndexedCalls = 0u;
};

// Validates geometry slice index bounds and non-zero counts prior to RHI recording.
[[nodiscard]] Result<void> ValidateAnalyticGeometrySlice(const AnalyticGeometrySlice& geometry) noexcept;

// Records dual-stream indexed-instanced analytic draws into an active RHI render pass:
//   slot 0 -> 20 B geometry vertex buffer @ geometry.vertexByteOffset
//   slot 1 -> 64 B birth page buffer @ segment.byteOffset
//   DrawIndexed(geometry.indexCount, segment.instanceCount, 0, 0, 0)
// Skips zero-instance segments cleanly and enforces overflow-safe byte range checks before encoding.
[[nodiscard]] Result<AnalyticRecordStats> RecordAnalyticDraws(rhi::CommandEncoder& encoder,
                                                              const AnalyticRecordDrawParams& params) noexcept;

// Per-viewport extraction summary produced by AnalyticParticleEmitter.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(16) on AnalyticFrameUniforms
#endif
struct AnalyticViewportFrameResult {
    uint16_t viewportId = 1u;
    uint64_t completedStep = 0u;
    bool culled = false;
    uint32_t visibleInstances = 0u;
    uint32_t drawSegments = 0u;
    uint64_t birthUploadBytes = 0u;
    uint64_t compactUploadBytes = 0u;
    bool usedCompaction = false;
    AnalyticFrameUniforms uniforms{};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// Analytic emitter configuration (matches Node 10 Halo & §6.1 wraparound vectors cleanly,
// and supports C18 color/alpha gradient, angular velocity curve, velocity-aligned stretch, and flipbook UV).
struct AnalyticEmitterConfig {
    uint64_t emitterId = 1u;
    uint64_t instanceSeed = 1u;
    uint32_t maxParticles = 64u;
    uint32_t stepHz = 60u;
    bool localSpace = false;
    Vec2 acceleration{0.0f, 0.0f};
    float orbitAngularVel = 0.0f;
    float tintRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    uint8_t blendMode = static_cast<uint8_t>(BlendMode::Alpha);
    AnalyticGeometryKind geometryKind = AnalyticGeometryKind::Quad;
    uint32_t maxSegmentsBudget = 0u; // 0 = unlimited direct segments
    AnalyticStretchConfig stretch{};
    AnalyticFlipbookConfig flipbook{};
    bool useSeparateSizeXYWeight = false;
    uint32_t statefulModuleMask = AnalyticStateful_None;
};

// Classifies a NEF1 dependency group for Analytic GPU eligibility, deterministically rejecting any
// stateful module (speed limit, dynamic forces, noise curl, collision, death cascade, trails, drag)
// with a specific AnalyticRejectReason so the planner routes to Compute or CPU.
[[nodiscard]] AnalyticEligibilityResult ClassifyNef1GroupForAnalytic(
    const Nef1Plan& plan, uint32_t groupRow, uint32_t extraStatefulMask = AnalyticStateful_None) noexcept;

// High-level analytic GPU particle emitter holding curve page (owned or borrowed slice), birth page pool,
// monotonic completed step cursor, drain latch, and multi-viewport extraction.
class AnalyticParticleEmitter {
public:
    AnalyticParticleEmitter() noexcept = default;
    ~AnalyticParticleEmitter() = default;
    AnalyticParticleEmitter(const AnalyticParticleEmitter&) = delete;
    AnalyticParticleEmitter& operator=(const AnalyticParticleEmitter&) = delete;
    AnalyticParticleEmitter(AnalyticParticleEmitter&&) noexcept = default;
    AnalyticParticleEmitter& operator=(AnalyticParticleEmitter&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const AnalyticEmitterConfig& config,
                                          uint64_t initialDeviceGeneration = 1u) noexcept;
    [[nodiscard]] Result<void> InitializeWithSharedCurvePage(AllocatorContext allocator,
                                                             const AnalyticEmitterConfig& config,
                                                             AnalyticCurvePage* sharedCurvePage,
                                                             const AnalyticCurveSlice& curveSlice,
                                                             uint64_t initialDeviceGeneration = 1u) noexcept;
    void Reset() noexcept;

    // Convenience spawn at the emitter's current completedStep.
    [[nodiscard]] Result<bool> TrySpawnParticle(const AnalyticBirthRecord& record, uint64_t lifetimeSteps,
                                                uint32_t& outSlotIndex, uint64_t& outBirthSeq) noexcept;

    // Step progression: advances completed step monotonically, expires dead particles,
    // and updates drain latch once emission is stopped and live count reaches 0.
    // Redraw at the same step (targetStep == completedStep) performs ZERO duplicate aging/spawning.
    [[nodiscard]] Result<uint32_t> AdvanceToStep(uint64_t targetStep) noexcept;
    void SetEmissionComplete(bool complete) noexcept;

    // Builds the 128-byte VS constant block for a given viewport affine transform at the current step.
    [[nodiscard]] AnalyticFrameUniforms BuildFrameUniforms(const Mat3& simToViewportAffine) const noexcept;

    // Evaluates all currently alive particles on CPU using the exact analytic VS equations
    // (for CPU-vs-Analytic verification and conservative bounds calculation).
    [[nodiscard]] Result<void> EvaluateLiveParticles(const Mat3& simToViewportAffine,
                                                     Array<AnalyticEvaluatedParticle>& outEvaluated) const noexcept;

    // Computes conservative 2D bounds covering all alive particles at the current step.
    [[nodiscard]] EmitterBounds2D ComputeCurrentBounds(const Mat3& simToWorldAffine) const noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] const AnalyticEmitterConfig& Config() const noexcept { return m_config; }
    [[nodiscard]] AnalyticCurvePage& CurvePage() noexcept {
        return m_sharedCurvePage != nullptr ? *m_sharedCurvePage : m_curvePage;
    }
    [[nodiscard]] const AnalyticCurvePage& CurvePage() const noexcept {
        return m_sharedCurvePage != nullptr ? *m_sharedCurvePage : m_curvePage;
    }
    [[nodiscard]] AnalyticCurveSlice& CurveSlice() noexcept { return m_curveSlice; }
    [[nodiscard]] const AnalyticCurveSlice& CurveSlice() const noexcept { return m_curveSlice; }
    [[nodiscard]] bool UsesSharedCurvePage() const noexcept { return m_sharedCurvePage != nullptr; }
    [[nodiscard]] AnalyticBirthPagePool& BirthPool() noexcept { return m_birthPool; }
    [[nodiscard]] const AnalyticBirthPagePool& BirthPool() const noexcept { return m_birthPool; }
    [[nodiscard]] uint64_t CompletedStep() const noexcept { return m_completedStep; }
    [[nodiscard]] bool IsDrained() const noexcept { return m_drainLatched; }
    [[nodiscard]] uint64_t DrainStep() const noexcept { return m_drainStep; }

private:
    [[nodiscard]] Result<void> ValidateConfig(const AnalyticEmitterConfig& config) const noexcept;

    AllocatorContext m_allocator{};
    AnalyticEmitterConfig m_config{};
    AnalyticCurvePage m_curvePage;
    AnalyticCurvePage* m_sharedCurvePage = nullptr;
    AnalyticCurveSlice m_curveSlice{};
    AnalyticBirthPagePool m_birthPool;
    uint64_t m_completedStep = 0u;
    bool m_emissionComplete = false;
    bool m_drainLatched = false;
    uint64_t m_drainStep = 0u;
    bool m_initialized = false;
};

// ============================================================================
// Multi-Emitter Analytic Birth-Page Batching (Shared Curve Page + Shared Birth Page)
// ============================================================================

struct AnalyticBatchAdvanceSummary {
    uint64_t completedStep = 0u;
    uint32_t totalExpired = 0u;
    uint32_t totalAlive = 0u;
    uint32_t totalFreeSlots = 0u;
    uint32_t drainedEmitterCount = 0u;
    bool allDrained = false;
};

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // structure padded due to alignas(16) on AnalyticFrameUniforms
#endif
struct AnalyticBatchEmitterDrawItem {
    uint32_t emitterIndex = 0u;
    uint64_t emitterId = 0u;
    bool culled = false;
    uint32_t aliveCount = 0u;
    uint32_t firstSegmentIndex = 0u;
    uint32_t segmentCount = 0u;
    uint64_t birthPartitionByteOffset = 0u;
    uint64_t birthPartitionByteSize = 0u;
    uint64_t compactUploadBytes = 0u;
    bool usedCompaction = false;
    EmitterBounds2D worldBounds{};
    AnalyticFrameUniforms uniforms{};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

struct AnalyticMultiEmitterViewportBatch {
    uint16_t viewportId = 1u;
    uint64_t completedStep = 0u;
    uint32_t visibleEmitterCount = 0u;
    uint32_t culledEmitterCount = 0u;
    uint32_t totalInstances = 0u;
    uint32_t totalSegments = 0u;
    uint64_t totalCompactUploadBytes = 0u;
    Array<AnalyticBatchEmitterDrawItem> emitters;
    Array<AnalyticDrawSegment> segments;

    AnalyticMultiEmitterViewportBatch() noexcept = default;
    explicit AnalyticMultiEmitterViewportBatch(AllocatorContext allocator) noexcept
        : emitters(allocator), segments(allocator) {}
    ~AnalyticMultiEmitterViewportBatch() = default;
    AnalyticMultiEmitterViewportBatch(const AnalyticMultiEmitterViewportBatch&) = delete;
    AnalyticMultiEmitterViewportBatch& operator=(const AnalyticMultiEmitterViewportBatch&) = delete;
    AnalyticMultiEmitterViewportBatch(AnalyticMultiEmitterViewportBatch&&) noexcept = default;
    AnalyticMultiEmitterViewportBatch& operator=(AnalyticMultiEmitterViewportBatch&&) noexcept = default;

    void Clear() noexcept {
        visibleEmitterCount = 0u;
        culledEmitterCount = 0u;
        totalInstances = 0u;
        totalSegments = 0u;
        totalCompactUploadBytes = 0u;
        emitters.Clear();
        segments.Clear();
    }
};

struct AnalyticBatchUploadSummary {
    uint32_t emittersUploaded = 0u;
    uint32_t rangesUploaded = 0u;
    uint64_t totalUploadBytes = 0u;
};

// Coordinates up to kAnalyticMaxBatchEmitters (16) analytic-eligible emitters sharing:
//   1. A single R32Float AnalyticCurvePage with disjoint 9-row per-emitter slices
//   2. Shared GPU birth-page buffer(s) partitioned into disjoint non-overlapping 64 B slot spans
// Ensures off-screen culling NEVER suppresses host-side high-age slot reclamation.
class AnalyticMultiEmitterBatch {
public:
    AnalyticMultiEmitterBatch() noexcept = default;
    ~AnalyticMultiEmitterBatch() = default;
    AnalyticMultiEmitterBatch(const AnalyticMultiEmitterBatch&) = delete;
    AnalyticMultiEmitterBatch& operator=(const AnalyticMultiEmitterBatch&) = delete;
    AnalyticMultiEmitterBatch(AnalyticMultiEmitterBatch&&) noexcept = default;
    AnalyticMultiEmitterBatch& operator=(AnalyticMultiEmitterBatch&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint32_t maxEmitters = kAnalyticMaxBatchEmitters,
                                          uint64_t initialDeviceGeneration = 1u) noexcept;
    void Reset() noexcept;

    // Adds an analytic-eligible emitter, allocating its disjoint curve slice and birth-page slot partition.
    // Stateful emitters are deterministically rejected with their specific AnalyticRejectReason.
    [[nodiscard]] Result<uint32_t> AddEmitter(const AnalyticEmitterConfig& config,
                                              AnalyticEligibilityResult* outEligibility = nullptr) noexcept;

    // Registers a shared physical GPU birth-page buffer covering all added emitters' partitions.
    [[nodiscard]] Result<uint32_t> RegisterSharedBirthPage(rhi::BufferHandle buffer, uint64_t bufferByteSize,
                                                           uint64_t baseByteOffset = 0u,
                                                           bool isCompactScratch = false) noexcept;

    // Advances EVERY emitter in the batch unconditionally (independent of viewport culling),
    // reclaiming all expired / high-age birth-page slots across all emitters with zero slot leaks.
    [[nodiscard]] Result<AnalyticBatchAdvanceSummary> AdvanceAllToStep(uint64_t targetStep) noexcept;

    // Extracts per-emitter uniforms & draw segments for one viewport with coarse AABB culling.
    // Culled emitters emit 0 segments and require 0 GPU birth-page uploads for this viewport.
    [[nodiscard]] Result<void> ExtractViewportBatch(uint16_t viewportId, const Rect2* cullViewportRect,
                                                    const Mat3& simToWorldAffine, const Mat3& simToViewportAffine,
                                                    uint32_t basePageIndex, uint32_t maxSegmentsBudget,
                                                    uint64_t completedFenceValue,
                                                    AnalyticMultiEmitterViewportBatch& outBatch) const noexcept;

    // Plans, executes, and commits incremental dirty birth-page uploads ONLY for visible emitters in `batch`.
    [[nodiscard]] Result<AnalyticBatchUploadSummary> UploadVisibleDirtySlots(
        rhi::IDevice& device, uint32_t pageIndex, const AnalyticMultiEmitterViewportBatch& batch,
        uint64_t completedFenceValue, uint64_t readFenceValue = 0u) noexcept;

    // Device-loss invalidation and shared page buffer rebinding across all batched emitters.
    void InvalidateDeviceGeneration(uint64_t nextDeviceGeneration) noexcept;
    [[nodiscard]] Result<void> RebindSharedBirthPage(uint32_t pageIndex, rhi::BufferHandle newBuffer,
                                                     uint64_t bufferByteSize, uint64_t baseByteOffset = 0u) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] uint32_t EmitterCount() const noexcept { return m_emitterCount; }
    [[nodiscard]] uint32_t MaxEmitters() const noexcept { return m_maxEmitters; }
    [[nodiscard]] uint64_t TotalSlotCapacity() const noexcept { return m_totalSlotCapacity; }
    [[nodiscard]] uint64_t RequiredBirthBufferBytes() const noexcept {
        return m_totalSlotCapacity * kAnalyticBirthRecordBytes;
    }
    [[nodiscard]] uint64_t CompletedStep() const noexcept { return m_completedStep; }
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept { return m_deviceGeneration; }
    [[nodiscard]] AnalyticCurvePage& SharedCurvePage() noexcept { return m_sharedCurvePage; }
    [[nodiscard]] const AnalyticCurvePage& SharedCurvePage() const noexcept { return m_sharedCurvePage; }

    [[nodiscard]] AnalyticParticleEmitter* TryGetEmitter(uint32_t index) noexcept {
        return index < m_emitters.Size() ? &m_emitters[index] : nullptr;
    }
    [[nodiscard]] const AnalyticParticleEmitter* TryGetEmitter(uint32_t index) const noexcept {
        return index < m_emitters.Size() ? &m_emitters[index] : nullptr;
    }
    [[nodiscard]] uint64_t EmitterSlotOffset(uint32_t index) const noexcept {
        return index < m_emitterSlotOffsets.Size() ? m_emitterSlotOffsets[index] : 0u;
    }

private:
    AllocatorContext m_allocator{};
    AnalyticCurvePage m_sharedCurvePage;
    Array<AnalyticParticleEmitter> m_emitters;
    Array<uint64_t> m_emitterSlotOffsets;
    uint32_t m_emitterCount = 0u;
    uint32_t m_maxEmitters = 0u;
    uint64_t m_totalSlotCapacity = 0u;
    uint64_t m_completedStep = 0u;
    uint64_t m_deviceGeneration = 1u;
    bool m_initialized = false;
};

} // namespace nova::vfx::analytic
